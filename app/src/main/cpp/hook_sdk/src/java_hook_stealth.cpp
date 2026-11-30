#include "java_hook_internal.h"

#include "logging.h"
#include "lsplant.hpp"

#include <string>
#include <vector>

namespace hook {
namespace detail {

namespace {

constexpr jint kModifierNative = 0x0100;
// Line number StackTraceElement uses for a native frame.
constexpr jint kNativeFrame = -2;

struct Local {
    JNIEnv *env;
    jobject ref;
    ~Local() {
        if (ref) env->DeleteLocalRef(ref);
    }
};

jmethodID Method(JNIEnv *env, const char *class_name, const char *name, const char *signature,
                 bool is_static) {
    jclass clazz = env->FindClass(class_name);
    if (!clazz) {
        env->ExceptionClear();
        return nullptr;
    }
    jmethodID id = is_static ? env->GetStaticMethodID(clazz, name, signature)
                             : env->GetMethodID(clazz, name, signature);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(clazz);
    return id;
}

// ---------------------------------------------------------------------------------------------
// Modifier.isNative(): the native flag is part of the runtime's access flags, so it would
// show on every hooked method. Report the method without it, except for the ones that were
// native to begin with: for them the flag is the truth.
// ---------------------------------------------------------------------------------------------
class GetModifiersHook final : public MethodHook {
public:
    void after(Param &param) override {
        void *method = lsplant::GetArtMethod(param.env, param.thisObject);
        // Not just the active hooks: a method whose hook was just removed keeps the flag
        // for a moment, until the calls inside the JNI trampoline have left.
        const State *state = method ? FindEverHooked(method) : nullptr;
        if (state && !state->was_native) {
            param.setResult(param.resultInt() & ~kModifierNative);
        }
    }
};

// ---------------------------------------------------------------------------------------------
// Stack traces: a hooked method shows up as an extra "Native Method" frame.
// ---------------------------------------------------------------------------------------------
struct Frame {
    std::string class_name;
    std::string method_name;
};

Frame ReadFrame(JNIEnv *env, jobject element) {
    const auto &cache = Cached();
    const Local class_name{env, env->CallObjectMethod(element, cache.stack_trace_get_class_name)};
    const Local method_name{env, env->CallObjectMethod(element, cache.stack_trace_get_method_name)};
    return {Utf8(env, static_cast<jstring>(class_name.ref)),
            Utf8(env, static_cast<jstring>(method_name.ref))};
}

jint Line(JNIEnv *env, jobject element) {
    return env->CallIntMethod(element, Cached().stack_trace_get_line_number);
}

jstring SourceFile(JNIEnv *env, State *state) {
    // Resolved here rather than at init: this native method implements a boot class
    // method, so the JNI caller context is that class and the hidden member is reachable.
    static jmethodID get_source_file =
        Method(env, "java/lang/Class", "getSourceFile", "()Ljava/lang/String;", false);
    if (!get_source_file) return nullptr;
    const Local file{env, env->CallObjectMethod(state->clazz, get_source_file)};
    if (env->ExceptionCheck()) env->ExceptionClear();
    return static_cast<jstring>(file.ref);
}

// A copy of `trace` without the frames hooks leave behind, or null when there is nothing to fix.
jobjectArray CleanTrace(JNIEnv *env, jobjectArray trace) {
    const auto &cache = Cached();
    const jsize length = env->GetArrayLength(trace);
    std::vector<jobject> kept;
    kept.reserve(length);
    bool changed = false;

    for (jsize i = 0; i < length; i++) {
        jobject element = env->GetObjectArrayElement(trace, i);
        if (!element) {
            env->ExceptionClear();
            break;
        }
        if (Line(env, element) == kNativeFrame) {
            const Frame frame = ReadFrame(env, element);
            State *state = FindStateByKey(frame.class_name + "#" + frame.method_name);
            if (state) {
                bool original_above = false;
                bool native_twin_above = false;
                if (i > 0) {
                    const Local above{env, env->GetObjectArrayElement(trace, i - 1)};
                    if (above.ref) {
                        const Frame twin = ReadFrame(env, above.ref);
                        const bool same_method = twin.class_name == frame.class_name &&
                                                 twin.method_name == frame.method_name;
                        const jint line = Line(env, above.ref);
                        original_above = same_method && line != kNativeFrame;
                        native_twin_above = same_method && line == kNativeFrame;
                    }
                }
                // The original is running right above: its own frame carries the real line
                // number, so ours is just a duplicate. A method that was native to begin
                // with shows the original as a native frame of the same name instead.
                if (original_above || (state->was_native && native_twin_above)) {
                    changed = true;
                    env->DeleteLocalRef(element);
                    continue;
                }
                // A native method seen from inside a callback looks exactly as it would
                // without the hook: nothing to rewrite.
                if (state->was_native) {
                    kept.push_back(element);
                    continue;
                }
                changed = true;
                // The trace was taken inside a callback: keep the method, as ordinary code.
                const Local class_name{env, env->NewStringUTF(frame.class_name.c_str())};
                const Local method_name{env, env->NewStringUTF(frame.method_name.c_str())};
                const Local source{env, SourceFile(env, state)};
                jobject fixed = env->NewObject(cache.stack_trace_element, cache.stack_trace_ctor,
                                               class_name.ref, method_name.ref, source.ref, -1);
                if (env->ExceptionCheck()) env->ExceptionClear();
                if (fixed) {
                    env->DeleteLocalRef(element);
                    element = fixed;
                }
            }
        }
        kept.push_back(element);
    }

    if (!changed) return nullptr;
    jobjectArray result = env->NewObjectArray(static_cast<jsize>(kept.size()),
                                              cache.stack_trace_element, nullptr);
    for (size_t i = 0; i < kept.size() && result; i++) {
        env->SetObjectArrayElement(result, static_cast<jsize>(i), kept[i]);
    }
    return result;
}

class StackTraceHook final : public MethodHook {
public:
    void after(Param &param) override {
        JNIEnv *env = param.env;
        const auto trace = static_cast<jobjectArray>(param.resultObject());
        if (!trace) return;
        if (jobjectArray cleaned = CleanTrace(env, trace)) param.setResult(cleaned);
    }
};

class AllStackTracesHook final : public MethodHook {
public:
    void after(Param &param) override {
        JNIEnv *env = param.env;
        const jobject map = param.resultObject();
        if (!map) return;
        const jmethodID entry_set = Method(env, "java/util/Map", "entrySet", "()Ljava/util/Set;", false);
        const jmethodID to_array = Method(env, "java/util/Set", "toArray", "()[Ljava/lang/Object;", false);
        const jmethodID get_value = Method(env, "java/util/Map$Entry", "getValue", "()Ljava/lang/Object;", false);
        const jmethodID set_value = Method(env, "java/util/Map$Entry", "setValue", "(Ljava/lang/Object;)Ljava/lang/Object;", false);
        if (!entry_set || !to_array || !get_value || !set_value) return;
        const Local entries{env, env->CallObjectMethod(map, entry_set)};
        if (!entries.ref) {
            env->ExceptionClear();
            return;
        }
        const Local array{env, env->CallObjectMethod(entries.ref, to_array)};
        if (!array.ref || env->ExceptionCheck()) {
            env->ExceptionClear();
            return;
        }
        const auto items = static_cast<jobjectArray>(array.ref);
        const jsize count = env->GetArrayLength(items);
        for (jsize i = 0; i < count; i++) {
            const Local entry{env, env->GetObjectArrayElement(items, i)};
            if (!entry.ref) continue;
            const Local value{env, env->CallObjectMethod(entry.ref, get_value)};
            const Local value_class{env, value.ref ? env->GetObjectClass(value.ref) : nullptr};
            const Local trace_class{env, env->FindClass("[Ljava/lang/StackTraceElement;")};
            if (env->ExceptionCheck()) env->ExceptionClear();
            if (!value.ref || !trace_class.ref || !env->IsSameObject(value_class.ref, trace_class.ref)) continue;
            const Local cleaned{env, CleanTrace(env, static_cast<jobjectArray>(value.ref))};
            if (cleaned.ref) env->CallObjectMethod(entry.ref, set_value, cleaned.ref);
        }
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
};

bool Hook(JNIEnv *env, const char *class_name, const char *name, const char *signature,
          bool is_static, MethodHook &hook) {
    jclass clazz = env->FindClass(class_name);
    if (!clazz) {
        env->ExceptionClear();
        return false;
    }
    jmethodID method = is_static ? env->GetStaticMethodID(clazz, name, signature)
                                 : env->GetMethodID(clazz, name, signature);
    if (env->ExceptionCheck() || !method) {
        env->ExceptionClear();
        env->DeleteLocalRef(clazz);
        return false;
    }
    jobject reflected = env->ToReflectedMethod(clazz, method, JNI_FALSE);
    env->DeleteLocalRef(clazz);
    if (env->ExceptionCheck() || !reflected) {
        env->ExceptionClear();
        return false;
    }
    const bool hooked = static_cast<bool>(Install(env, reflected, &hook));
    env->DeleteLocalRef(reflected);
    return hooked;
}

}  // namespace

bool InstallStealth(JNIEnv *env) {
    const HookBridge::Options options = CurrentOptions();
    bool ok = true;
    if (options.hideFromReflection) {
        // getModifiers() is abstract on Executable; Method and Constructor each declare it.
        static GetModifiersHook modifiers_hook;
        const bool methods = Hook(env, "java/lang/reflect/Method", "getModifiers", "()I", false, modifiers_hook);
        const bool constructors =
            Hook(env, "java/lang/reflect/Constructor", "getModifiers", "()I", false, modifiers_hook);
        if (!methods || !constructors) LOGE("cannot hide the native flag from Modifier");
        ok &= methods && constructors;
    }
    if (options.hideFromStackTraces) {
        // These hooks live for the life of the process: their handles are dropped on purpose.
        static StackTraceHook stack_trace_hook;
        static AllStackTracesHook all_stack_traces_hook;
        // Throwable.getStackTrace() comes from nativeGetStackTrace(); Thread.getStackTrace()
        // from VMStack.getThreadStackTrace(). Which overloads exist varies by release.
        bool any = Hook(env, "java/lang/Throwable", "nativeGetStackTrace",
                        "(Ljava/lang/Object;)[Ljava/lang/StackTraceElement;", true, stack_trace_hook);
        any |= Hook(env, "dalvik/system/VMStack", "getThreadStackTrace",
                    "(Ljava/lang/Thread;)[Ljava/lang/StackTraceElement;", true, stack_trace_hook);
        any |= Hook(env, "dalvik/system/VMStack", "getThreadStackTrace",
                    "(Ljava/lang/Throwable;)[Ljava/lang/StackTraceElement;", true, stack_trace_hook);
        if (any) {
            // Optional: only some releases have it.
            Hook(env, "dalvik/system/VMStack", "getAllStackTraces", "()Ljava/util/Map;", true,
                 all_stack_traces_hook);
        } else {
            LOGE("cannot clean hooked methods out of stack traces");
        }
        ok &= any;
    }
    return ok;
}

}  // namespace detail
}  // namespace hook
