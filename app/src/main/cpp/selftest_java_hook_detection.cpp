#include "selftest_java_hook.h"

namespace selftest {

// What a hooked method looks like to the app: reflection, stack traces, and callers
// that compiled the method away before it was hooked.
size_t Occurrences(const std::string &text, const std::string &part) {
    size_t count = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) {
        count++;
    }
    return count;
}

void RunDetection(Report &r, JNIEnv *env, const Target &t) {
    const char *value_frame = "com.io.hook.NativeHookTargets.computeValue:";
    const char *trace_frame = "com.io.hook.NativeHookTargets.traceInside:";
    {
        const std::string plain = Modifiers(env, t, "computeValue");
        FunctionHook transparent(nullptr, nullptr);
        const hook::Unhook value_hook = t.Hook("computeValue", kInt2, &transparent);
        const hook::Unhook trace_hook = t.Hook("traceInside", "()Ljava/lang/String;", &transparent);

        const std::string masked = Modifiers(env, t, "computeValue");
        // Taken inside the original, which runs below the hooked frame.
        const std::string inside = t.Str("traceInside", "()Ljava/lang/String;");

        std::string from_callback;
        FunctionHook capture([&](Param &) { from_callback = Trace(env); });
        const hook::Unhook capture_hook = t.Hook("computeValue", kInt2, &capture);
        CallInt(env, t, "computeValue", 1, 2);
        capture_hook.unhook();
        value_hook.unhook();
        trace_hook.unhook();
        const std::string restored = Modifiers(env, t, "computeValue");

        const bool modifiers_hidden = Contains(plain, "not-native") && Contains(masked, "not-native") &&
                                      !Contains(masked, "|native") && !Contains(masked, "native int") &&
                                      Contains(restored, "not-native");
        r.Check("Modifier.isNative() stays false and toString() shows no native", modifiers_hidden, masked);
        // Only the hooked method's frames matter: other genuinely native frames keep their -2.
        r.Check("stack trace taken inside the original has no extra frame",
                Contains(inside, trace_frame) && !Contains(inside, "traceInside:-2") &&
                    !Contains(inside, "traceInside:-1") &&
                    Occurrences(inside, "NativeHookTargets.traceInside:") == 1, inside);
        r.Check("stack trace taken inside a callback shows ordinary code",
                Contains(from_callback, "computeValue:-1;") && !Contains(from_callback, "computeValue:-2"),
                from_callback);
    }
    {
        // Get the JIT to compile caller() with callee() inlined, then hook callee().
        const jmethodID caller = t.Static("caller", "(I)I");
        jint sink = 0;
        for (int i = 0; i < 200000; i++) sink += env->CallStaticIntMethod(t.clazz, caller, i);
        (void) sink;
        usleep(400000);

        int hits = 0;
        FunctionHook hook([&](Param &) { hits++; });
        const hook::Unhook unhook = t.Hook("callee", "(I)I", &hook);
        env->CallStaticIntMethod(t.clazz, caller, 1);
        const int before_deopt = hits;
        const bool deoptimized = HookBridge::deoptimize(env, t.clazz, caller);
        hits = 0;
        env->CallStaticIntMethod(t.clazz, caller, 1);
        const int after_deopt = hits;
        unhook.unhook();
        r.Info("inlined caller: hook hits before deoptimize=" + S(before_deopt) + ", after=" + S(after_deopt) +
               ", deoptimize=" + S(deoptimized));
        r.Check("deoptimize() makes an inlining caller reach the hook", deoptimized && after_deopt == 2,
                "before=" + S(before_deopt) + " after=" + S(after_deopt));
    }
}

}  // namespace selftest
