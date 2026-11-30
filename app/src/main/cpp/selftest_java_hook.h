#pragma once

// Helpers of the dex-free Java hook self-test, shared by selftest_java_hook*.cpp.

#include "hook_java.h"

#include <android/log.h>
#include <unistd.h>

#include <functional>
#include <stdexcept>
#include <string>

#define LOG_TAG "HookDemo"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

namespace selftest {

using hook::HookBridge;
using hook::MethodHook;
using hook::Param;

struct Report {
    int total = 0;
    int passed = 0;
    std::string text;

    void Check(const std::string &name, bool ok, const std::string &detail = {}) {
        total++;
        if (ok) passed++;
        text += ok ? "PASS  " : "FAIL  ";
        text += name;
        if (!detail.empty()) text += "  [" + detail + "]";
        text += "\n";
        LOGI("%s %s %s", ok ? "PASS" : "FAIL", name.c_str(), detail.c_str());
    }

    void Info(const std::string &line) { text += "INFO  " + line + "\n"; }
};

// A hook whose behavior is given by two functions.
class FunctionHook final : public MethodHook {
public:
    using Fn = std::function<void(Param &)>;

    FunctionHook(Fn before, Fn after = nullptr, int priority = PRIORITY_DEFAULT)
        : before_(std::move(before)), after_(std::move(after)) {
        this->priority = priority;
    }

    void before(Param &param) override {
        if (before_) before_(param);
    }

    void after(Param &param) override {
        if (after_) after_(param);
    }

private:
    Fn before_;
    Fn after_;
};

inline std::string Utf8(JNIEnv *env, jstring string) {
    if (!string) return "(null)";
    const char *utf = env->GetStringUTFChars(string, nullptr);
    const std::string text(utf);
    env->ReleaseStringUTFChars(string, utf);
    return text;
}

inline std::string S(long long value) { return std::to_string(value); }

inline bool Contains(const std::string &text, const char *part) {
    return text.find(part) != std::string::npos;
}

// NativeHookTargets.class and shortcuts to its statics.
struct Target {
    JNIEnv *env;
    jclass clazz;

    jmethodID Static(const char *name, const char *signature) const {
        return env->GetStaticMethodID(clazz, name, signature);
    }

    hook::Unhook Hook(const char *name, const char *signature, MethodHook *callback) const {
        return HookBridge::hook(env, clazz, name, signature, callback);
    }

    // Calls the static method, which takes at most one String argument, and returns its String.
    std::string Str(const char *name, const char *signature, jstring argument = nullptr) const {
        const jstring result =
            static_cast<jstring>(env->CallStaticObjectMethod(clazz, Static(name, signature), argument));
        const std::string text = Utf8(env, result);
        if (result) env->DeleteLocalRef(result);
        return text;
    }
};

constexpr const char *kInt2 = "(II)I";

inline jint CallInt(JNIEnv *env, const Target &t, const char *name, jint a, jint b) {
    return env->CallStaticIntMethod(t.clazz, t.Static(name, kInt2), a, b);
}

// Frames of a trace taken right now, as "class.method:line;...".
inline std::string Trace(JNIEnv *env) {
    jclass throwable_class = env->FindClass("java/lang/Throwable");
    const jobject throwable =
        env->NewObject(throwable_class, env->GetMethodID(throwable_class, "<init>", "()V"));
    const jobject trace = env->CallObjectMethod(
        throwable, env->GetMethodID(throwable_class, "getStackTrace", "()[Ljava/lang/StackTraceElement;"));
    jclass targets = env->FindClass("com/io/hook/NativeHookTargets");
    const auto dumped = static_cast<jstring>(env->CallStaticObjectMethod(
        targets,
        env->GetStaticMethodID(targets, "dump", "([Ljava/lang/StackTraceElement;)Ljava/lang/String;"), trace));
    const std::string text = Utf8(env, dumped);
    env->DeleteLocalRef(targets);
    env->DeleteLocalRef(trace);
    env->DeleteLocalRef(throwable);
    env->DeleteLocalRef(throwable_class);
    return text;
}

// "modifiers|toString|native-or-not" of the (II)I method `name`, from a fresh Method object.
inline std::string Modifiers(JNIEnv *env, const Target &t, const char *name) {
    const jstring argument = env->NewStringUTF(name);
    const jstring result = static_cast<jstring>(env->CallStaticObjectMethod(
        t.clazz, t.Static("modifiersOf", "(Ljava/lang/String;)Ljava/lang/String;"), argument));
    const std::string text = Utf8(env, result);
    env->DeleteLocalRef(argument);
    if (result) env->DeleteLocalRef(result);
    return text;
}

void RunValues(Report &r, JNIEnv *env, const Target &t);
void RunControl(Report &r, JNIEnv *env, const Target &t);
void RunDetection(Report &r, JNIEnv *env, const Target &t);
void RunReceiver(Report &r, JNIEnv *env, const Target &t);
void RunNative(Report &r, JNIEnv *env, const Target &t);
void RunStress(Report &r, JNIEnv *env, const Target &t);

}  // namespace selftest
