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
    static void Finish(Param &param, size_t arg_count, bool is_static) {
        param.arg_count_ = arg_count;
        param.static_ = is_static;
    }
    // The receiver the original is to run on: thisObject, as callbacks may have replaced it.
    static jobject Receiver(const Param &param) { return param.thisObject; }
    static void Caught(Param &param, jthrowable throwable) { param.throwable_ = throwable; }
    // Makes the call fail with `throwable` without running the original.
    static void Fail(Param &param, jthrowable throwable) {
        param.throwable_ = throwable;
        param.return_early_ = true;
    }
    static void ClearResult(Param &param) { std::memset(&param.result_, 0, sizeof(jvalue)); }
    static void KeepGoing(Param &param) { param.return_early_ = false; }
};

// Calls of one method that are inside the generic JNI trampoline (see java_hook.cpp).
// Shared by every State ever made for the method.
struct MethodEntries {
    std::atomic<int> active{0};
    std::atomic<bool> draining{false};
};

namespace detail {

// The instance an instance hook is bound to, as a weak global ref. Shared between the
// callback list, the snapshots of it in-flight calls hold, and the Unhook handle: the
// reference is deleted only when the last of them is gone, never while a call may still
// compare against it.
struct ReceiverRef {
    jweak ref = nullptr;
    ~ReceiverRef();
};

// One registered callback. `receiver` limits it to the calls on that instance.
struct Callback {
    MethodHook *callback;
    std::shared_ptr<ReceiverRef> receiver;  // null: every call of the method
};

// Comparison key of an entry, as Unhook carries it.
inline bool SameCallback(const Callback &entry, const MethodHook *callback,
                         const std::shared_ptr<ReceiverRef> &receiver) {
    return entry.callback == callback && entry.receiver == receiver;
}

}  // namespace detail

struct State {
    void *target = nullptr;    // ArtMethod* of the hooked method
    void *backup = nullptr;    // ArtMethod* of the copy that still runs the original code
    jobject method = nullptr;  // global ref to the reflected method or constructor
    jclass clazz = nullptr;    // global ref to the declaring class
    std::string shorty;
    std::string key;  // "dotted.Class#method", the way stack traces name it
    bool is_static = false;
    // True when the method was native before the hook: its native flag and frames are its own.
    bool was_native = false;
    uint32_t original_flags = 0;  // access flags before the hook
    std::shared_ptr<MethodEntries> entries;
    void *entry = nullptr;  // per-hook JNI entry code
    std::mutex mutex;       // guards changes to `callbacks`
    std::atomic<bool> active{false};
    // True while the method is bound to `entry`: from the hook until the deferred restore.
    std::atomic<bool> bound{false};
    // Read and written through std::atomic_load / std::atomic_store.
    std::shared_ptr<const std::vector<detail::Callback>> callbacks;
};

struct MethodInfo {
    std::string shorty;
    std::string key;
    bool is_static = false;
    bool is_native = false;
    bool is_constructor = false;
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

// Serializes every call into LSPlant that changes what ART runs (Hook, HookNative,
// UnHook, Deoptimize) and the reads of its records. Hold it only from native code:
// LSPlant may suspend every thread while it is held. The same thread may take it again.
std::recursive_mutex &LsplantMutex();

JNIEnv *CurrentEnv();

std::string Utf8(JNIEnv *env, jstring string);

void ThrowRuntimeException(JNIEnv *env, const char *message);

// Shorty, stack-trace name and what kind of member a reflected method or constructor is.
bool ReadMethod(JNIEnv *env, jobject method, MethodInfo &info);

// The active hook on the method behind `art_method`, if any.
State *FindActiveByTarget(void *art_method);

// The newest hook ever made for that method, removed or not. Lock-free: safe anywhere.
State *FindEverHooked(const void *art_method);

bool IsActiveHook(void *art_method);

// The active hook whose method stack traces name `key`, or null.
State *FindStateByKey(const std::string &key);

// Hooks `method`, or adds the callback to its existing hook. With `receiver` the callback
// only runs for calls on that instance; the method must then be a non-static, non-constructor
// one. `receiver` is null otherwise.
Unhook Install(JNIEnv *env, jobject method, MethodHook *callback, jobject receiver = nullptr);

Unhook MakeUnhook(State *state, MethodHook *callback, std::shared_ptr<ReceiverRef> receiver);

// Removes the callback (the one on `receiver`, if given) and restores the method once its
// last callback is gone.
void Remove(JNIEnv *env, State *state, MethodHook *callback,
            const std::shared_ptr<ReceiverRef> &receiver = {});

// Runs `method` with one jvalue per parameter. `nonvirtual` calls exactly that
// method (what the backup of a hook needs); otherwise instance calls dispatch
// virtually. A thrown exception stays pending and leaves `out` zero.
void Call(JNIEnv *env, bool is_static, bool nonvirtual, jobject thiz, jclass clazz,
          jmethodID method, const jvalue *args, char ret, jvalue &out);

// Hooks that make hooked methods look untouched; defined in java_hook_stealth.cpp.
bool InstallStealth(JNIEnv *env);

// Wraps both helpers of the generic JNI trampoline: a call entering a method this engine
// unhooked a moment ago still lands in the engine's entry instead of the restored
// ArtMethod::data, and calls inside the trampoline are counted per method.
bool InstallEntryGuard();

// Restores the method of an unhooked state once no call is inside the trampoline for it.
void RequestFinish(State *state);
void FinishUnhook(JNIEnv *env, State *state);

}  // namespace detail
}  // namespace hook
