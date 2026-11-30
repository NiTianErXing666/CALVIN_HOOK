#include "java_hook_internal.h"

#include "elf_symbol_resolver.h"
#include "hook_sdk.h"
#include "jni_thunk.h"
#include "logging.h"
#include "lsplant.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace hook {
namespace detail {

namespace {

constexpr jint kModifierStatic = 0x0008;

JavaVM *g_vm = nullptr;
HookBridge::Options g_options;
Cache g_cache;

// Where the members are declared matters: getDeclaringClass() and getName() live on
// java.lang.reflect.Member (Executable does not declare them), getReturnType() only
// exists on Method, and a constructor returns void.
struct Reflect {
    jclass constructor_class = nullptr;
    jmethodID get_return_type = nullptr;
    jmethodID get_parameter_types = nullptr;
    jmethodID get_name = nullptr;
    jmethodID get_declaring_class = nullptr;
    jmethodID class_get_name = nullptr;

    bool Complete() const {
        return constructor_class && get_return_type && get_parameter_types && get_name &&
               get_declaring_class && class_get_name;
    }
} g_reflect;

// Held only for a lookup or a map update, never across a call into ART: a
// thread blocked here would still be runnable and stall ScopedSuspendAll.
std::shared_mutex g_mutex;
std::unordered_map<void *, State *> g_by_target;
std::unordered_map<std::string, State *> g_by_key;

// One installation at a time. Threads waiting for it are in native state, so
// it may be held across the suspend-all inside LSPlant.
std::mutex g_install;

struct Local {
    JNIEnv *env;
    jobject ref;
    ~Local() {
        if (ref) env->DeleteLocalRef(ref);
    }
};

char TypeShorty(JNIEnv *env, jclass type) {
    const Local name{env, env->CallObjectMethod(type, g_reflect.class_get_name)};
    const std::string text = Utf8(env, static_cast<jstring>(name.ref));
    if (text == "void") return 'V';
    if (text == "boolean") return 'Z';
    if (text == "byte") return 'B';
    if (text == "char") return 'C';
    if (text == "short") return 'S';
    if (text == "int") return 'I';
    if (text == "long") return 'J';
    if (text == "float") return 'F';
    if (text == "double") return 'D';
    if (!text.empty() && text[0] == '[') return '[';
    return 'L';
}

// A snapshot of the callbacks that stays valid while it is used.
std::shared_ptr<const std::vector<MethodHook *>> CallbacksOf(const State &state) {
    return std::atomic_load(&state.callbacks);
}

Unhook Attach(State *state, MethodHook *callback) {
    std::lock_guard lock(state->mutex);
    const auto current = CallbacksOf(*state);
    auto next = std::make_shared<std::vector<MethodHook *>>();
    if (current) *next = *current;
    // Higher priority first; equal priorities keep registration order.
    next->insert(std::upper_bound(next->begin(), next->end(), callback,
                                  [](const MethodHook *a, const MethodHook *b) {
                                      return a->priority > b->priority;
                                  }),
                 callback);
    std::atomic_store(&state->callbacks,
                      std::shared_ptr<const std::vector<MethodHook *>>(std::move(next)));
    return MakeUnhook(state, callback);
}

}  // namespace

Unhook MakeUnhook(State *state, MethodHook *callback) { return Unhook(state, callback); }

JNIEnv *CurrentEnv() {
    JNIEnv *env = nullptr;
    if (!g_vm || g_vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) {
        return nullptr;
    }
    return env;
}

void SetJavaVM(JavaVM *vm) { g_vm = vm; }

void SetOptions(const HookBridge::Options &options) { g_options = options; }

void SetReflect(jclass constructor_class, jmethodID get_return_type, jmethodID get_parameter_types,
                jmethodID get_name, jmethodID get_declaring_class, jmethodID class_get_name) {
    g_reflect.constructor_class = constructor_class;
    g_reflect.get_return_type = get_return_type;
    g_reflect.get_parameter_types = get_parameter_types;
    g_reflect.get_name = get_name;
    g_reflect.get_declaring_class = get_declaring_class;
    g_reflect.class_get_name = class_get_name;
}

const Cache &Cached() { return g_cache; }

Cache &MutableCache() { return g_cache; }

HookBridge::Options CurrentOptions() { return g_options; }

std::string Utf8(JNIEnv *env, jstring string) {
    if (!string) return {};
    const char *utf = env->GetStringUTFChars(string, nullptr);
    if (!utf) {
        env->ExceptionClear();
        return {};
    }
    std::string result(utf);
    env->ReleaseStringUTFChars(string, utf);
    return result;
}

void ThrowRuntimeException(JNIEnv *env, const char *message) {
    if (env->ExceptionCheck() || !g_cache.runtime_exception) return;
    env->ThrowNew(g_cache.runtime_exception, message);
}

bool ReadMethod(JNIEnv *env, jobject method, MethodInfo &info) {
    if (!g_reflect.Complete() || !g_cache.executable_get_modifiers) return false;
    const jint modifiers = env->CallIntMethod(method, g_cache.executable_get_modifiers);
    info.is_static = (modifiers & kModifierStatic) != 0;

    const Local name{env, env->CallObjectMethod(method, g_reflect.get_name)};
    const Local declaring{env, env->CallObjectMethod(method, g_reflect.get_declaring_class)};
    const Local class_name{
        env, declaring.ref ? env->CallObjectMethod(declaring.ref, g_reflect.class_get_name) : nullptr};

    if (env->IsInstanceOf(method, g_reflect.constructor_class)) {
        info.shorty.push_back('V');
    } else {
        const Local return_type{env, env->CallObjectMethod(method, g_reflect.get_return_type)};
        info.shorty.push_back(TypeShorty(env, static_cast<jclass>(return_type.ref)));
    }

    const Local types{env, env->CallObjectMethod(method, g_reflect.get_parameter_types)};
    const jsize count = types.ref ? env->GetArrayLength(static_cast<jobjectArray>(types.ref)) : 0;
    for (jsize i = 0; i < count && !env->ExceptionCheck(); i++) {
        const Local type{env, env->GetObjectArrayElement(static_cast<jobjectArray>(types.ref), i)};
        info.shorty.push_back(TypeShorty(env, static_cast<jclass>(type.ref)));
    }

    if (env->ExceptionCheck() || !name.ref || !declaring.ref) {
        env->ExceptionClear();
        return false;
    }
    info.key = Utf8(env, static_cast<jstring>(class_name.ref)) + "#" +
               Utf8(env, static_cast<jstring>(name.ref));
    return true;
}

void Call(JNIEnv *env, bool is_static, bool nonvirtual, jobject thiz, jclass clazz, jmethodID method,
          const jvalue *args, char ret, jvalue &out) {
    // `method` is a jmethodID, or the backup ArtMethod* of a hook: ART treats an
    // aligned pointer as the method itself, whichever jmethodID type the runtime uses.
    if (is_static) {
        switch (ret) {
            case 'V': env->CallStaticVoidMethodA(clazz, method, args); break;
            case 'Z': out.z = env->CallStaticBooleanMethodA(clazz, method, args); break;
            case 'B': out.b = env->CallStaticByteMethodA(clazz, method, args); break;
            case 'C': out.c = env->CallStaticCharMethodA(clazz, method, args); break;
            case 'S': out.s = env->CallStaticShortMethodA(clazz, method, args); break;
            case 'I': out.i = env->CallStaticIntMethodA(clazz, method, args); break;
            case 'J': out.j = env->CallStaticLongMethodA(clazz, method, args); break;
            case 'F': out.f = env->CallStaticFloatMethodA(clazz, method, args); break;
            case 'D': out.d = env->CallStaticDoubleMethodA(clazz, method, args); break;
            default: out.l = env->CallStaticObjectMethodA(clazz, method, args); break;
        }
    } else if (nonvirtual) {
        switch (ret) {
            case 'V': env->CallNonvirtualVoidMethodA(thiz, clazz, method, args); break;
            case 'Z': out.z = env->CallNonvirtualBooleanMethodA(thiz, clazz, method, args); break;
            case 'B': out.b = env->CallNonvirtualByteMethodA(thiz, clazz, method, args); break;
            case 'C': out.c = env->CallNonvirtualCharMethodA(thiz, clazz, method, args); break;
            case 'S': out.s = env->CallNonvirtualShortMethodA(thiz, clazz, method, args); break;
            case 'I': out.i = env->CallNonvirtualIntMethodA(thiz, clazz, method, args); break;
            case 'J': out.j = env->CallNonvirtualLongMethodA(thiz, clazz, method, args); break;
            case 'F': out.f = env->CallNonvirtualFloatMethodA(thiz, clazz, method, args); break;
            case 'D': out.d = env->CallNonvirtualDoubleMethodA(thiz, clazz, method, args); break;
            default: out.l = env->CallNonvirtualObjectMethodA(thiz, clazz, method, args); break;
        }
    } else {
        switch (ret) {
            case 'V': env->CallVoidMethodA(thiz, method, args); break;
            case 'Z': out.z = env->CallBooleanMethodA(thiz, method, args); break;
            case 'B': out.b = env->CallByteMethodA(thiz, method, args); break;
            case 'C': out.c = env->CallCharMethodA(thiz, method, args); break;
            case 'S': out.s = env->CallShortMethodA(thiz, method, args); break;
            case 'I': out.i = env->CallIntMethodA(thiz, method, args); break;
            case 'J': out.j = env->CallLongMethodA(thiz, method, args); break;
            case 'F': out.f = env->CallFloatMethodA(thiz, method, args); break;
            case 'D': out.d = env->CallDoubleMethodA(thiz, method, args); break;
            default: out.l = env->CallObjectMethodA(thiz, method, args); break;
        }
    }
    // A thrown exception stays pending; the result is not a value then.
    if (env->ExceptionCheck()) std::memset(&out, 0, sizeof(jvalue));
}

namespace {

// Entry point of every hooked method, reached through the generated JNI thunk.
// Object arguments of a native call may be "transition" references: pointers into the
// spill slots of the generic JNI frame rather than regular local references. They only
// mean something while that frame is on top of the stack, so turn them into real
// local references right away. They are freed when this native call returns.
jobject Localize(JNIEnv *env, jobject reference) {
    if (!reference) return nullptr;
    jobject local = env->NewLocalRef(reference);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return local;
}

void Dispatch(void *context, JNIEnv *env, jobject thiz, jvalue *frame) {
    auto *state = static_cast<State *>(context);
    thiz = state->is_static ? nullptr : Localize(env, thiz);
    for (size_t i = 0; i < state->shorty.size() - 1; i++) {
        if (state->shorty[1 + i] == 'L' || state->shorty[1 + i] == '[') {
            frame[1 + i].l = Localize(env, frame[1 + i].l);
        }
    }
    Param param = ParamAccess::Make(env, thiz, state->shorty.c_str(), frame + 1, frame[0]);
    ParamAccess::Finish(param, state->shorty.size() - 1);

    // A snapshot: callbacks may unhook themselves, and unhook() must not wait
    // for a callback that is blocked on something the unhooking thread holds.
    const auto callbacks = CallbacksOf(*state);

    if (callbacks) {
        for (MethodHook *callback : *callbacks) {
            try {
                callback->before(param);
            } catch (const std::exception &e) {
                ThrowRuntimeException(env, e.what());
            } catch (...) {
                ThrowRuntimeException(env, "hook callback threw");
            }
            if (env->ExceptionCheck()) {
                // Like Xposed: a before callback that throws is skipped.
                env->ExceptionClear();
                ParamAccess::ClearResult(param);
                ParamAccess::KeepGoing(param);
                continue;
            }
            if (!param.willCallOriginal()) break;
        }
    }

    if (param.willCallOriginal()) {
        Call(env, state->is_static, true, thiz, state->clazz, static_cast<jmethodID>(state->backup),
             frame + 1, state->shorty[0], ParamAccess::Result(param));
        if (env->ExceptionCheck()) {
            // A plain local reference on purpose: after() gets to inspect it, and the
            // reference lives until this native call returns.
            const jthrowable thrown = static_cast<jthrowable>(env->ExceptionOccurred());
            env->ExceptionClear();
            ParamAccess::Caught(param, thrown);
        }
    }

    if (callbacks) {
        for (auto it = callbacks->rbegin(); it != callbacks->rend(); ++it) {
            const jvalue last_result = ParamAccess::Result(param);
            const jthrowable last_throwable = param.getThrowable();
            try {
                (*it)->after(param);
            } catch (const std::exception &e) {
                ThrowRuntimeException(env, e.what());
            } catch (...) {
                ThrowRuntimeException(env, "hook callback threw");
            }
            if (env->ExceptionCheck()) {
                // Like Xposed: an after callback that throws leaves the result alone.
                env->ExceptionClear();
                ParamAccess::Result(param) = last_result;
                ParamAccess::Caught(param, last_throwable);
            }
        }
    }

    if (jthrowable throwable = param.getThrowable()) {
        env->Throw(throwable);
        ParamAccess::ClearResult(param);
    }
}

}  // namespace

State *FindActiveByTarget(void *art_method) {
    std::shared_lock lock(g_mutex);
    const auto it = g_by_target.find(art_method);
    return it != g_by_target.end() && it->second->active ? it->second : nullptr;
}

bool IsActiveHook(void *art_method) { return FindActiveByTarget(art_method) != nullptr; }

State *FindStateByKey(const std::string &key) {
    std::shared_lock lock(g_mutex);
    const auto it = g_by_key.find(key);
    return it != g_by_key.end() && it->second->active ? it->second : nullptr;
}

Unhook Install(JNIEnv *env, jobject method, MethodHook *callback) {
    if (!env || !method || !callback) return {};
    void *target = lsplant::GetArtMethod(env, method);
    if (!target) {
        LOGE("the object to hook is not a reflected method");
        return {};
    }

    std::lock_guard install(g_install);
    if (State *state = FindActiveByTarget(target)) return Attach(state, callback);

    auto state = std::make_unique<State>();
    MethodInfo info;
    if (!ReadMethod(env, method, info)) {
        LOGE("cannot describe the method to hook");
        return {};
    }
    state->shorty = info.shorty;
    state->key = info.key;
    state->is_static = info.is_static;

    const JniThunk thunk = BuildJniThunk(state->shorty, Dispatch, state.get());
    if (!thunk.entry) {
        LOGE("unsupported signature: shorty %s", state->shorty.c_str());
        return {};
    }
    state->entry = thunk.entry;

    state->backup = lsplant::HookNative(env, method, thunk.entry);
    if (!state->backup) return {};

    const Local declaring{env, env->CallObjectMethod(method, g_reflect.get_declaring_class)};
    state->method = env->NewGlobalRef(method);
    state->clazz = declaring.ref ? static_cast<jclass>(env->NewGlobalRef(declaring.ref)) : nullptr;
    if (env->ExceptionCheck() || !state->method || !state->clazz) {
        env->ExceptionClear();
        LOGE("cannot keep references on the hooked method");
        (void) lsplant::UnHook(env, method);
        return {};
    }

    // States are never freed: a thread that entered the original through this
    // hook before it was removed may still be running it.
    State *installed = state.release();
    installed->active = true;
    {
        std::unique_lock lock(g_mutex);
        g_by_target[target] = installed;
        g_by_key[installed->key] = installed;
    }
    return Attach(installed, callback);
}

void Remove(JNIEnv *env, State *state, MethodHook *callback) {
    std::lock_guard lock(state->mutex);
    const auto current = CallbacksOf(*state);
    if (!current || std::find(current->begin(), current->end(), callback) == current->end()) return;

    auto next = std::make_shared<std::vector<MethodHook *>>();
    for (MethodHook *cb : *current) {
        if (cb != callback) next->push_back(cb);
    }
    const bool empty = next->empty();
    std::atomic_store(&state->callbacks,
                      std::shared_ptr<const std::vector<MethodHook *>>(std::move(next)));
    if (!empty) return;

    state->active = false;
    if (!lsplant::UnHook(env, state->method)) {
        LOGE("failed to restore a hooked method; it stays intercepted");
    }
}

}  // namespace detail
}  // namespace hook
