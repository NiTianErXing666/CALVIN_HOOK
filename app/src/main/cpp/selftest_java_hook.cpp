#include "selftest_java_hook.h"

// Self-test of the dex-free Java hook. The targets are NativeHookTargets.java and the
// cases live in selftest_java_hook_values.cpp / _control.cpp / _detection.cpp /
// _receiver.cpp / _native.cpp.

std::string RunJavaHookSelfTest(JNIEnv *env) {
    selftest::Report r;
    const jclass local = env->FindClass("com/io/hook/NativeHookTargets");
    const selftest::Target t{env, local};
    r.Check("engine initialized", hook::HookBridge::isInitialized());
    if (local) {
        selftest::RunValues(r, env, t);
        selftest::RunControl(r, env, t);
        selftest::RunDetection(r, env, t);
        selftest::RunReceiver(r, env, t);
        selftest::RunNative(r, env, t);
        selftest::RunStress(r, env, t);
    }
    if (local) env->DeleteLocalRef(local);
    r.text += "\nNative Java hook: " + std::to_string(r.passed) + "/" + std::to_string(r.total) + " passed";
    return r.text;
}
