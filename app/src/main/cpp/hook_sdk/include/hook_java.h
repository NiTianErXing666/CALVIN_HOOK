#pragma once

#include <jni.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Java method hooking from C++, without generating or loading any dex.
//
// A hooked method is turned into an ART native method bound to generated
// machine code, which hands every call to the registered callbacks as plain
// jvalues (nothing is boxed). The original stays callable as the "backup".

#if defined(__GNUC__)
#define HOOK_JAVA_API __attribute__((visibility("default")))
#else
#define HOOK_JAVA_API
#endif

namespace hook {

struct State;

class MethodHook;

class Unhook;

namespace detail {
Unhook MakeUnhook(State *state, MethodHook *callback);
}  // namespace detail

class HookBridge;

// One call of a hooked method, as passed to MethodHook::before() and after().
class HOOK_JAVA_API Param {
public:
    JNIEnv *env = nullptr;         // valid for the duration of the call only
    jobject thisObject = nullptr;  // null for static methods

    size_t argCount() const { return arg_count_; }

    // One character per parameter plus the return type first: Z B C S I J F D L or [.
    const char *shorty() const { return shorty_; }

    char argType(size_t index) const { return index < arg_count_ ? shorty_[index + 1] : '\0'; }

    jint argInt(size_t index) const { return args_[index].i; }
    jlong argLong(size_t index) const { return args_[index].j; }
    jboolean argBoolean(size_t index) const { return args_[index].z; }
    jbyte argByte(size_t index) const { return args_[index].b; }
    jchar argChar(size_t index) const { return args_[index].c; }
    jshort argShort(size_t index) const { return args_[index].s; }
    jfloat argFloat(size_t index) const { return args_[index].f; }
    jdouble argDouble(size_t index) const { return args_[index].d; }
    jobject argObject(size_t index) const { return args_[index].l; }
    jstring argString(size_t index) const { return static_cast<jstring>(args_[index].l); }

    // UTF-8 copy of a String argument. Empty for null or non-String values.
    std::string argUtf8(size_t index) const;

    void setArg(size_t index, jint value) { args_[index].i = value; }
    void setArg(size_t index, jlong value) { args_[index].j = value; }
    void setArg(size_t index, jboolean value) { args_[index].z = value; }
    void setArg(size_t index, jbyte value) { args_[index].b = value; }
    void setArg(size_t index, jchar value) { args_[index].c = value; }
    void setArg(size_t index, jshort value) { args_[index].s = value; }
    void setArg(size_t index, jfloat value) { args_[index].f = value; }
    void setArg(size_t index, jdouble value) { args_[index].d = value; }
    void setArg(size_t index, jobject value) { args_[index].l = value; }

    // Result of the original in after(), or whatever an earlier callback set.
    // Zero when the call threw.
    jint resultInt() const { return result_.i; }
    jlong resultLong() const { return result_.j; }
    jboolean resultBoolean() const { return result_.z; }
    jbyte resultByte() const { return result_.b; }
    jchar resultChar() const { return result_.c; }
    jshort resultShort() const { return result_.s; }
    jfloat resultFloat() const { return result_.f; }
    jdouble resultDouble() const { return result_.d; }
    jobject resultObject() const { return result_.l; }

    bool hasThrowable() const { return throwable_ != nullptr; }
    jthrowable getThrowable() const { return throwable_; }

    // A result set here is returned to the caller and the original is not run.
    // In before(), lower priority callbacks are skipped as well.
    void setResult(jint value) { SetResult(value, &result_.i); }
    void setResult(jlong value) { SetResult(value, &result_.j); }
    void setResult(jboolean value) { SetResult(value, &result_.z); }
    void setResult(jbyte value) { SetResult(value, &result_.b); }
    void setResult(jchar value) { SetResult(value, &result_.c); }
    void setResult(jshort value) { SetResult(value, &result_.s); }
    void setResult(jfloat value) { SetResult(value, &result_.f); }
    void setResult(jdouble value) { SetResult(value, &result_.d); }
    void setResult(jobject value) { SetResult(value, &result_.l); }

    // Returns the current result without running the original.
    void skipOriginal() { return_early_ = true; }

    bool willCallOriginal() const { return !return_early_; }

    // Makes the call throw `throwable` (or rethrows the original's exception
    // in after()) without running the original.
    void setThrowable(jthrowable throwable) {
        throwable_ = throwable;
        return_early_ = true;
    }

    // Creates the exception with FindClass()/ThrowNew(); nothing happens when the class
    // cannot be loaded.
    void setThrowable(const char *class_name, const char *message);

    // After the original threw: swallow the exception and return the current result.
    void clearThrowable() { throwable_ = nullptr; }

private:
    friend struct ParamAccess;

    template <typename T, typename U>
    void SetResult(T value, U *slot) {
        *slot = value;
        throwable_ = nullptr;
        return_early_ = true;
    }

    Param(JNIEnv *env, jobject thiz, const char *shorty, jvalue *args, jvalue &result)
        : env(env), thisObject(thiz), shorty_(shorty), args_(args), result_(result) {}

    size_t arg_count_ = 0;
    const char *shorty_ = "";
    jvalue *args_ = nullptr;
    jvalue &result_;
    jthrowable throwable_ = nullptr;
    bool return_early_ = false;
};

// Base class of the callback passed to HookBridge::hook(). The caller owns the object:
// it has to outlive the hook.
class HOOK_JAVA_API MethodHook {
public:
    static constexpr int PRIORITY_HIGHEST = 10000;
    static constexpr int PRIORITY_DEFAULT = 50;
    static constexpr int PRIORITY_LOWEST = -10000;

    // Higher priorities run first in before() and last in after().
    int priority = PRIORITY_DEFAULT;

    virtual ~MethodHook() = default;

    virtual void before(Param &) {}

    virtual void after(Param &) {}
};

// Handle on one registered callback.
class HOOK_JAVA_API Unhook {
public:
    Unhook() = default;

    explicit operator bool() const { return state_ != nullptr; }

    // Removes the callback; a second call does nothing. The method is restored once
    // its last callback is gone. Needs the calling thread attached to the VM.
    void unhook() const;

    bool isHooked() const;

    MethodHook *callback() const { return callback_; }

private:
    friend Unhook detail::MakeUnhook(State *state, MethodHook *callback);

    Unhook(State *state, MethodHook *callback) : state_(state), callback_(callback) {}

    State *state_ = nullptr;
    MethodHook *callback_ = nullptr;
};

class HOOK_JAVA_API HookBridge {
public:
    struct Options {
        // Hide the native flag a hooked method carries, from Modifier and from getModifiers().
        bool hideFromReflection = true;
        // Remove the extra frame a hooked method leaves in stack traces.
        bool hideFromStackTraces = true;
    };

    // Starts the engine. Call it once from JNI_OnLoad(), or from a thread attached to the
    // VM with no Java frames of its own: LSPlant reads hidden members, which only those
    // contexts are allowed to do. Idempotent and thread-safe; the options of the first
    // call win.
    static bool init(JNIEnv *env);

    // The options of the first call win.
    static bool init(JNIEnv *env, const Options &options);

    static bool isInitialized();

    // Hooks a method or constructor. The first callback installs the hook; further
    // callbacks on the same method share it. Returns a null handle on failure.
    static Unhook hook(JNIEnv *env, jobject method, MethodHook *callback);

    static Unhook hook(JNIEnv *env, jclass clazz, jmethodID method, MethodHook *callback);

    // `signature` is the JVM descriptor, e.g. "(ILjava/lang/String;)V".
    static Unhook hook(JNIEnv *env, jclass clazz, const char *name, const char *signature,
                       MethodHook *callback);

    // Every method named `name` that `clazz` declares itself.
    static std::vector<Unhook> hookAllMethods(JNIEnv *env, jclass clazz, const char *name,
                                              MethodHook *callback);

    static std::vector<Unhook> hookAllConstructors(JNIEnv *env, jclass clazz,
                                                   MethodHook *callback);

    // Removes one callback; the method is restored when its last callback is gone.
    static void unhook(JNIEnv *env, jobject method, MethodHook *callback);

    static void unhook(JNIEnv *env, jclass clazz, jmethodID method, MethodHook *callback);

    static bool isHooked(JNIEnv *env, jobject method);

    static bool isHooked(JNIEnv *env, jclass clazz, jmethodID method);

    // Makes the method run interpreted so that code it calls is not inlined into it.
    // Callers that already inlined a hooked method keep doing so until they are
    // deoptimized in turn.
    static bool deoptimize(JNIEnv *env, jobject method);

    static bool deoptimize(JNIEnv *env, jclass clazz, jmethodID method);

    // Calls the method as it was before any hook, with one jvalue per parameter.
    // `thiz` is ignored for static methods. `result` is zero when the call throws;
    // the exception stays pending.
    static jvalue invokeOriginal(JNIEnv *env, jobject method, jobject thiz, const jvalue *args);

    static jvalue invokeOriginal(JNIEnv *env, jclass clazz, jmethodID method, jobject thiz,
                                 const jvalue *args);
};

}  // namespace hook
