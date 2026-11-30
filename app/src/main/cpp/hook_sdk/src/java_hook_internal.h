#pragma once

// Shared by java_hook.cpp (engine), java_hook_api.cpp (public API) and
// java_hook_stealth.cpp (detection surface). Internal to the library.

#include "hook_java.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace hook {

// Lets the dispatcher drive Param without widening the public API.
struct ParamAccess {
    static Param Make(JNIEnv *env, jobject thiz, const char *shorty, jvalue *args, jvalue &result) {
        return Param(env, thiz, shorty, args, result);
    }
    static jvalue &Result(Param &param) { return param.result_; }
    static void Finish(Param &param, size_t arg_count) { param.arg_count_ = arg_count; }
    static void Caught(Param &param, jthrowable throwable) { param.throwable_ = throwable; }
    static void ClearResult(Param &param) { std::memset(&param.result_, 0, sizeof(jvalue)); }
    static void KeepGoing(Param &param) { param.return_early_ = false; }
};

struct State {
    void *target = nullptr;    // ArtMethod* of the hooked method
    void *backup = nullptr;    // ArtMethod* of the copy that still runs the original code
    jobject method = nullptr;  // global ref to the reflected method or constructor
    jclass clazz = nullptr;    // global ref to the declaring class
    std::string shorty;
    std::string key;  // "dotted.Class#method", the way stack traces name it
    bool is_static = false;
    void *entry = nullptr;  // per-hook JNI entry code
    std::mutex mutex;       // guards changes to `callbacks`
    std::atomic<bool> active{false};
    // Read and written through std::atomic_load / std::atomic_store.
    std::shared_ptr<const std::vector<MethodHook *>> callbacks;
};

struct MethodInfo {
    std::string shorty;
    std::string key;
    bool is_static = false;
};

struct Cache {
    jclass runtime_exception = nullptr;
    jclass stack_trace_element = nullptr;
    jmethodID stack_trace_ctor = nullptr;
    jmethodID stack_trace_get_class_name = nullptr;
    jmethodID stack_trace_get_method_name = nullptr;
    jmethodID stack_trace_get_line_number = nullptr;
    jmethodID executable_get_modifiers = nullptr;
};

namespace detail {

// Values read at init.
const Cache &Cached();

// Filled in by HookBridge::init().
Cache &MutableCache();

void SetJavaVM(JavaVM *vm);

void SetOptions(const HookBridge::Options &options);

void SetReflect(jclass constructor_class, jmethodID get_return_type, jmethodID get_parameter_types,
                jmethodID get_name, jmethodID get_declaring_class, jmethodID class_get_name);

HookBridge::Options CurrentOptions();

JNIEnv *CurrentEnv();

std::string Utf8(JNIEnv *env, jstring string);

void ThrowRuntimeException(JNIEnv *env, const char *message);

// Shorty, stack-trace name and static-ness of a reflected method or constructor.
bool ReadMethod(JNIEnv *env, jobject method, MethodInfo &info);

// The active hook on the method behind `art_method`, if any.
State *FindActiveByTarget(void *art_method);

bool IsActiveHook(void *art_method);

// The active hook whose method stack traces name `key`, or null.
State *FindStateByKey(const std::string &key);

// Hooks `method`, or adds the callback to its existing hook.
Unhook Install(JNIEnv *env, jobject method, MethodHook *callback);

Unhook MakeUnhook(State *state, MethodHook *callback);

// Removes the callback and restores the method once its last callback is gone.
void Remove(JNIEnv *env, State *state, MethodHook *callback);

// Runs `method` with one jvalue per parameter. `nonvirtual` calls exactly that
// method (what the backup of a hook needs); otherwise instance calls dispatch
// virtually. A thrown exception stays pending and leaves `out` zero.
void Call(JNIEnv *env, bool is_static, bool nonvirtual, jobject thiz, jclass clazz,
          jmethodID method, const jvalue *args, char ret, jvalue &out);

// Hooks that make hooked methods look untouched; defined in java_hook_stealth.cpp.
bool InstallStealth(JNIEnv *env);

}  // namespace detail
}  // namespace hook
