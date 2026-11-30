#include "hook_java.h"

#include "java_hook_internal.h"

#include "elf_symbol_resolver.h"
#include "hook_sdk.h"
#include "logging.h"
#include "lsplant.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace hook {

std::string Param::argUtf8(size_t index) const {
    if (index >= arg_count_) return {};
    return detail::Utf8(env, static_cast<jstring>(args_[index].l));
}

void Param::setThrowable(const char *class_name, const char *message) {
    if (!class_name || env->ExceptionCheck()) return;
    jclass clazz = env->FindClass(class_name);
    if (!clazz) {
        env->ExceptionClear();
        return;
    }
    env->ThrowNew(clazz, message ? message : "");
    env->DeleteLocalRef(clazz);
    // The local reference keeps the exception alive until this call returns.
    const jobject thrown = env->ExceptionOccurred();
    env->ExceptionClear();
    setThrowable(static_cast<jthrowable>(thrown));
}

void Unhook::unhook() const {
    if (!state_) return;
    JNIEnv *env = detail::CurrentEnv();
    if (!env) {
        LOGE("unhook() called from a thread that is not attached to the VM");
        return;
    }
    detail::Remove(env, state_, callback_, receiver_);
}

bool Unhook::isHooked() const {
    if (!state_ || !state_->active) return false;
    const auto callbacks = std::atomic_load(&state_->callbacks);
    if (!callbacks) return false;
    return std::any_of(callbacks->begin(), callbacks->end(), [&](const detail::Callback &entry) {
        return detail::SameCallback(entry, callback_, receiver_);
    });
}

namespace {

std::once_flag g_init_once;
std::atomic<bool> g_initialized{false};

jclass GlobalClass(JNIEnv *env, const char *name) {
    jclass local = env->FindClass(name);
    if (!local) {
        env->ExceptionClear();
        return nullptr;
    }
    jclass global = static_cast<jclass>(env->NewGlobalRef(local));
    env->DeleteLocalRef(local);
    return global;
}

// A method of java.lang.Class, looked up on that class rather than on the class being hooked.
jmethodID ClassMethod(JNIEnv *env, const char *name, const char *signature) {
    jclass class_class = env->FindClass("java/lang/Class");
    if (!class_class) {
        env->ExceptionClear();
        return nullptr;
    }
    const jmethodID id = env->GetMethodID(class_class, name, signature);
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(class_class);
    return id;
}

jmethodID Method(JNIEnv *env, jclass clazz, const char *name, const char *signature, bool is_static) {
    jmethodID id = is_static ? env->GetStaticMethodID(clazz, name, signature)
                             : env->GetMethodID(clazz, name, signature);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return id;
}

bool InitLsplant(JNIEnv *env) {
    InitElfSymbolResolver();
    lsplant::InitInfo info;
    info.inline_hooker = [](void *target, void *hooker) -> void * {
        void *orig = nullptr;
        return HookInstall(target, hooker, &orig) == HOOK_OK ? orig : nullptr;
    };
    info.inline_unhooker = [](void *func) -> bool { return HookUninstall(func) == HOOK_OK; };
    info.art_symbol_resolver = [](std::string_view symbol) -> void * { return ArtSymbolResolver(symbol); };
    info.art_symbol_prefix_resolver = [](std::string_view prefix) -> void * {
        return ArtSymbolPrefixResolver(prefix);
    };
    // Names that look like proguard output instead of LSPlant's defaults.
    info.generated_class_name = "a";
    info.generated_source_name = "";
    info.generated_field_name = "b";
    info.generated_method_name = "{target}";
    return lsplant::Init(env, info);
}

bool InitCache(JNIEnv *env) {
    auto &cache = detail::MutableCache();
    cache.runtime_exception = GlobalClass(env, "java/lang/RuntimeException");
    cache.stack_trace_element = GlobalClass(env, "java/lang/StackTraceElement");
    jclass executable = GlobalClass(env, "java/lang/reflect/Executable");
    jclass clazz_class = GlobalClass(env, "java/lang/Class");
    jclass member = GlobalClass(env, "java/lang/reflect/Member");
    jclass method_class = GlobalClass(env, "java/lang/reflect/Method");
    jclass constructor_class = GlobalClass(env, "java/lang/reflect/Constructor");
    if (!cache.runtime_exception || !cache.stack_trace_element || !executable || !clazz_class || !member ||
        !method_class || !constructor_class) {
        return false;
    }
    cache.stack_trace_ctor =
        Method(env, cache.stack_trace_element, "<init>", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;I)V", false);
    cache.stack_trace_get_class_name = Method(env, cache.stack_trace_element, "getClassName", "()Ljava/lang/String;", false);
    cache.stack_trace_get_method_name = Method(env, cache.stack_trace_element, "getMethodName", "()Ljava/lang/String;", false);
    cache.stack_trace_get_line_number = Method(env, cache.stack_trace_element, "getLineNumber", "()I", false);
    cache.executable_get_modifiers = Method(env, executable, "getModifiers", "()I", false);
    detail::SetReflect(constructor_class,
                       Method(env, method_class, "getReturnType", "()Ljava/lang/Class;", false),
                       Method(env, executable, "getParameterTypes", "()[Ljava/lang/Class;", false),
                       Method(env, member, "getName", "()Ljava/lang/String;", false),
                       Method(env, member, "getDeclaringClass", "()Ljava/lang/Class;", false),
                       Method(env, clazz_class, "getName", "()Ljava/lang/String;", false));
    return cache.stack_trace_ctor && cache.stack_trace_get_class_name &&
           cache.stack_trace_get_method_name && cache.stack_trace_get_line_number &&
           cache.executable_get_modifiers;
}

bool InitOnce(JNIEnv *env, const HookBridge::Options &options) {
    JavaVM *vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK) return false;
    detail::SetJavaVM(vm);
    detail::SetOptions(options);
    if (!InitLsplant(env) || !detail::InstallEntryGuard()) {
        LOGE("LSPlant initialization failed, Java hooks are disabled");
        return false;
    }
    if (!InitCache(env)) {
        LOGE("cannot cache the reflective members Java hooks rely on");
        return false;
    }
    // Before the stealth hooks: they are installed through the engine itself.
    g_initialized = true;
    if ((options.hideFromReflection || options.hideFromStackTraces) && !detail::InstallStealth(env)) {
        LOGE("failed to hide hooks from reflection and stack traces");
    }
    return true;
}

bool EnsureInit(JNIEnv *env) { return g_initialized || HookBridge::init(env); }

jmethodID DeclaringClass(JNIEnv *env) {
    static const jmethodID id = ClassMethod(env, "getDeclaringClass", "()Ljava/lang/Class;");
    return id;
}

jobject Reflected(JNIEnv *env, jclass clazz, jmethodID method) {
    jobject reflected = env->ToReflectedMethod(clazz, method, JNI_FALSE);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return nullptr;
    }
    return reflected;
}

struct Local {
    JNIEnv *env;
    jobject ref;
    ~Local() {
        if (ref) env->DeleteLocalRef(ref);
    }
};

}  // namespace

bool HookBridge::init(JNIEnv *env) { return init(env, Options{}); }

bool HookBridge::init(JNIEnv *env, const Options &options) {
    if (!env) return false;
    bool ok = false;
    std::call_once(g_init_once, [&] { ok = InitOnce(env, options); });
    return ok || g_initialized;
}

bool HookBridge::isInitialized() { return g_initialized; }

Unhook HookBridge::hook(JNIEnv *env, jobject method, MethodHook *callback) {
    if (!EnsureInit(env)) return {};
    return detail::Install(env, method, callback);
}

Unhook HookBridge::hook(JNIEnv *env, jclass clazz, jmethodID method, MethodHook *callback) {
    if (!EnsureInit(env) || !clazz || !method) return {};
    const Local reflected{env, Reflected(env, clazz, method)};
    if (!reflected.ref) LOGE("cannot reflect jmethodID %p", method);
    return reflected.ref ? detail::Install(env, reflected.ref, callback) : Unhook{};
}

Unhook HookBridge::hook(JNIEnv *env, jclass clazz, const char *name, const char *signature,
                        MethodHook *callback) {
    if (!EnsureInit(env) || !clazz || !name || !signature) return {};
    // GetMethodID() only knows instance methods.
    jmethodID method = env->GetMethodID(clazz, name, signature);
    if (env->ExceptionCheck() || !method) {
        env->ExceptionClear();
        method = env->GetStaticMethodID(clazz, name, signature);
        if (env->ExceptionCheck() || !method) {
            env->ExceptionClear();
            return {};
        }
    }
    return hook(env, clazz, method, callback);
}

Unhook HookBridge::hookInstance(JNIEnv *env, jobject instance, jmethodID method, MethodHook *callback) {
    if (!EnsureInit(env) || !instance || !method) return {};
    const Local class_of{env, env->GetObjectClass(instance)};
    if (!class_of.ref) {
        env->ExceptionClear();
        return {};
    }
    const Local reflected{env, Reflected(env, static_cast<jclass>(class_of.ref), method)};
    if (!reflected.ref) LOGE("cannot reflect jmethodID %p", method);
    return reflected.ref ? detail::Install(env, reflected.ref, callback, instance) : Unhook{};
}

Unhook HookBridge::hookInstance(JNIEnv *env, jobject instance, const char *name, const char *signature,
                                MethodHook *callback) {
    if (!EnsureInit(env) || !instance || !name || !signature) return {};
    const Local class_of{env, env->GetObjectClass(instance)};
    if (!class_of.ref) {
        env->ExceptionClear();
        return {};
    }
    // GetMethodID() on the instance's class lands on the override that would run.
    const jmethodID method = env->GetMethodID(static_cast<jclass>(class_of.ref), name, signature);
    if (env->ExceptionCheck() || !method) {
        env->ExceptionClear();
        return {};
    }
    return hookInstance(env, instance, method, callback);
}

std::vector<Unhook> HookBridge::hookAllMethods(JNIEnv *env, jclass clazz, const char *name,
                                               MethodHook *callback) {
    std::vector<Unhook> result;
    if (!EnsureInit(env) || !clazz || !name) return result;
    const jmethodID declared = ClassMethod(env, "getDeclaredMethods", "()[Ljava/lang/reflect/Method;");
    if (!declared) return result;
    const Local methods{env, env->CallObjectMethod(clazz, declared)};
    if (!methods.ref) {
        env->ExceptionClear();
        return result;
    }
    jclass method_class = GlobalClass(env, "java/lang/reflect/Method");
    const jmethodID get_name =
        method_class ? Method(env, method_class, "getName", "()Ljava/lang/String;", false) : nullptr;
    if (method_class) env->DeleteGlobalRef(method_class);
    if (!get_name) return result;
    const auto array = static_cast<jobjectArray>(methods.ref);
    const jsize count = env->GetArrayLength(array);
    for (jsize i = 0; i < count; i++) {
        const Local method{env, env->GetObjectArrayElement(array, i)};
        if (!method.ref) continue;
        const Local method_name{env, env->CallObjectMethod(method.ref, get_name)};
        if (detail::Utf8(env, static_cast<jstring>(method_name.ref)) != name) continue;
        if (Unhook unhook = detail::Install(env, method.ref, callback)) result.push_back(unhook);
    }
    return result;
}

std::vector<Unhook> HookBridge::hookAllConstructors(JNIEnv *env, jclass clazz,
                                                    MethodHook *callback) {
    std::vector<Unhook> result;
    if (!EnsureInit(env) || !clazz) return result;
    const jmethodID declared =
        ClassMethod(env, "getDeclaredConstructors", "()[Ljava/lang/reflect/Constructor;");
    if (!declared) return result;
    const Local constructors{env, env->CallObjectMethod(clazz, declared)};
    if (!constructors.ref) {
        env->ExceptionClear();
        return result;
    }
    const auto array = static_cast<jobjectArray>(constructors.ref);
    const jsize count = env->GetArrayLength(array);
    for (jsize i = 0; i < count; i++) {
        const Local constructor{env, env->GetObjectArrayElement(array, i)};
        if (!constructor.ref) continue;
        if (Unhook unhook = detail::Install(env, constructor.ref, callback)) result.push_back(unhook);
    }
    return result;
}

void HookBridge::unhook(JNIEnv *env, jobject method, MethodHook *callback) {
    if (!env || !method || !callback || !g_initialized) return;
    if (void *target = lsplant::GetArtMethod(env, method)) {
        if (State *state = detail::FindActiveByTarget(target)) detail::Remove(env, state, callback);
    }
}

void HookBridge::unhook(JNIEnv *env, jclass clazz, jmethodID method, MethodHook *callback) {
    if (!env || !clazz || !method) return;
    const Local reflected{env, Reflected(env, clazz, method)};
    if (reflected.ref) unhook(env, reflected.ref, callback);
}

bool HookBridge::isHooked(JNIEnv *env, jobject method) {
    if (!env || !method || !g_initialized) return false;
    void *target = lsplant::GetArtMethod(env, method);
    return target && detail::IsActiveHook(target);
}

bool HookBridge::isHooked(JNIEnv *env, jclass clazz, jmethodID method) {
    if (!env || !clazz || !method) return false;
    const Local reflected{env, Reflected(env, clazz, method)};
    return reflected.ref && isHooked(env, reflected.ref);
}

bool HookBridge::deoptimize(JNIEnv *env, jobject method) {
    if (!env || !method || !g_initialized) return false;
    std::lock_guard lock(detail::LsplantMutex());
    return lsplant::Deoptimize(env, method);
}

bool HookBridge::deoptimize(JNIEnv *env, jclass clazz, jmethodID method) {
    if (!env || !clazz || !method) return false;
    const Local reflected{env, Reflected(env, clazz, method)};
    return reflected.ref && deoptimize(env, reflected.ref);
}

jvalue HookBridge::invokeOriginal(JNIEnv *env, jobject method, jobject thiz, const jvalue *args) {
    jvalue result{};
    if (!env || !method) return result;
    const jvalue empty{};
    if (!args) args = &empty;
    if (void *target = lsplant::GetArtMethod(env, method)) {
        if (State *state = detail::FindActiveByTarget(target)) {
            detail::Call(env, state->is_static, true, thiz, state->clazz,
                         static_cast<jmethodID>(state->backup), args, state->shorty[0], result);
            return result;
        }
    }
    MethodInfo info;
    if (!detail::ReadMethod(env, method, info)) return result;
    jclass clazz = nullptr;
    if (info.is_static) {
        clazz = static_cast<jclass>(env->CallObjectMethod(method, DeclaringClass(env)));
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return result;
        }
    }
    detail::Call(env, info.is_static, false, thiz, clazz, env->FromReflectedMethod(method),
                 args, info.shorty[0], result);
    return result;
}

jvalue HookBridge::invokeOriginal(JNIEnv *env, jclass clazz, jmethodID method, jobject thiz,
                                  const jvalue *args) {
    if (!env || !method) return {};
    const Local reflected{env, Reflected(env, clazz, method)};
    return reflected.ref ? invokeOriginal(env, reflected.ref, thiz, args) : jvalue{};
}

}  // namespace hook
