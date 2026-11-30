#include "selftest_java_hook.h"

namespace selftest {

// Arguments and return values, as the generated JNI thunk hands them over.
void RunValues(Report &r, JNIEnv *env, const Target &t) {
    {
        FunctionHook hook([](Param &p) { p.setArg(0, 100); p.setArg(1, 200); },
                          [](Param &p) { p.setResult(p.resultInt() * 5); });
        const hook::Unhook unhook = t.Hook("computeValue", kInt2, &hook);
        const jint hooked = CallInt(env, t, "computeValue", 1, 2);
        const bool flagged = HookBridge::isHooked(env, t.clazz, t.Static("computeValue", kInt2));
        unhook.unhook();
        const jint restored = CallInt(env, t, "computeValue", 1, 2);
        r.Check("static (II)I: before rewrites args, after rewrites result",
                unhook && flagged && hooked == 1500 && restored == 3 && !unhook.isHooked(),
                "hooked=" + S(hooked) + " restored=" + S(restored));
    }
    {
        const jobject instance = env->NewObject(t.clazz, env->GetMethodID(t.clazz, "<init>", "(I)V"), 1);
        const jmethodID method = env->GetMethodID(t.clazz, "instanceValue", "(I)I");
        // References handed to a callback are only valid during that call: compare inside it.
        bool same_receiver = false;
        FunctionHook hook(nullptr, [&](Param &p) {
            same_receiver = p.thisObject && env->IsSameObject(p.thisObject, instance);
            p.setResult(p.resultInt() * 10);
        });
        const hook::Unhook unhook = t.Hook("instanceValue", "(I)I", &hook);
        const jint hooked = env->CallIntMethod(instance, method, 21);
        unhook.unhook();
        const jint restored = env->CallIntMethod(instance, method, 21);
        r.Check("instance method: thisObject and result",
                hooked == 420 && restored == 42 && same_receiver,
                "hooked=" + S(hooked) + " restored=" + S(restored) + " receiver=" + S(same_receiver));
        env->DeleteLocalRef(instance);
    }
    {
        const char *signature = "(IJLjava/lang/String;DFZBCSIDFLjava/lang/Object;JI)J";
        const jstring text = env->NewStringUTF("x");
        const jmethodID method = t.Static("mixed", signature);
        const jlong before = env->CallStaticLongMethod(t.clazz, method, 1, (jlong) 2, text, 1.5, 2.5f, JNI_TRUE,
                                                       (jbyte) 3, (jchar) 'a', (jshort) 4, 5, 6.5, 7.5f, nullptr,
                                                       (jlong) 8, 9);
        std::string seen;
        FunctionHook hook([&](Param &p) {
            seen = S(p.argInt(0)) + "," + S(p.argLong(1)) + "," + p.argUtf8(2) + "," + S(p.argDouble(3)) + "," +
                   S(p.argFloat(4)) + "," + S(p.argBoolean(5)) + "," + S(p.argByte(6)) + "," + S(p.argChar(7)) + "," +
                   S(p.argShort(8)) + "," + S(p.argInt(9)) + "," + S(p.argDouble(10)) + "," + S(p.argFloat(11)) + "," +
                   (p.argObject(12) ? "obj" : "null") + "," + S(p.argLong(13)) + "," + S(p.argInt(14)) + "," +
                   p.argType(2) + (p.argCount() == 15 ? ",15" : ",?");
            p.setArg(0, 10);
            p.setArg(3, 2.5);
            p.setArg(11, 8.5f);
            p.setArg(5, JNI_FALSE);
            p.setArg(12, p.argString(2));
        });
        const hook::Unhook unhook = t.Hook("mixed", signature, &hook);
        const jlong hooked = env->CallStaticLongMethod(t.clazz, method, 1, (jlong) 2, text, 1.5, 2.5f, JNI_TRUE,
                                                       (jbyte) 3, (jchar) 'a', (jshort) 4, 5, 6.5, 7.5f, nullptr,
                                                       (jlong) 8, 9);
        unhook.unhook();
        r.Check("15 mixed parameters: integer and float registers plus stack",
                before == 147 && hooked == 158 &&
                    // S() prints the integral part only; hooked == 158 is the exact check.
                    seen == "1,2,x,1,2,1,3,97,4,5,6,7,null,8,9,L,15",
                "before=" + S(before) + " hooked=" + S(hooked) + " args=" + seen);
        env->DeleteLocalRef(text);
    }
    {
        double seen_a = 0;
        float seen_b = 0;
        FunctionHook hook([&](Param &p) {
            seen_a = p.argDouble(0);
            seen_b = p.argFloat(1);
        }, [](Param &p) { p.setResult(p.resultDouble() + 1.0); });
        const hook::Unhook unhook = t.Hook("fp", "(DFD)D", &hook);
        const jdouble hooked = env->CallStaticDoubleMethod(t.clazz, t.Static("fp", "(DFD)D"), 1.5, 2.5f, 0.5);
        unhook.unhook();
        const jdouble restored = env->CallStaticDoubleMethod(t.clazz, t.Static("fp", "(DFD)D"), 1.5, 2.5f, 0.5);
        r.Check("float and double arguments, double return",
                hooked == 8.0 && restored == 7.0 && seen_a == 1.5 && seen_b == 2.5f,
                "hooked=" + S(hooked) + " restored=" + S(restored));
    }
    {
        const jstring text = env->NewStringUTF("ab");
        FunctionHook hook([](Param &p) { p.setResult(p.env->NewStringUTF("hooked")); });
        const hook::Unhook unhook = t.Hook("str", "(Ljava/lang/String;)Ljava/lang/String;", &hook);
        const std::string hooked = t.Str("str", "(Ljava/lang/String;)Ljava/lang/String;", text);
        unhook.unhook();
        const std::string restored = t.Str("str", "(Ljava/lang/String;)Ljava/lang/String;", text);
        env->DeleteLocalRef(text);
        r.Check("String argument and result, original skipped", hooked == "hooked" && restored == "[ab]",
                hooked + " / " + restored);
    }
    {
        const jstring text = env->NewStringUTF("ab");
        const char *signature = "(Ljava/lang/Object;)Ljava/lang/Object;";
        FunctionHook hook([](Param &p) { p.setResult(static_cast<jobject>(nullptr)); });
        const hook::Unhook unhook = t.Hook("obj", signature, &hook);
        const jobject hooked = env->CallStaticObjectMethod(t.clazz, t.Static("obj", signature), text);
        unhook.unhook();
        const jobject restored = env->CallStaticObjectMethod(t.clazz, t.Static("obj", signature), text);
        r.Check("object result set to null", hooked == nullptr && restored != nullptr);
        env->DeleteLocalRef(text);
    }
    {
        // One hook per return type, each overriding the result in before().
        const char *names[] = {"boolValue", "byteValue", "charValue", "shortValue",
                               "intValue",  "longValue", "floatValue", "doubleValue"};
        const char *returns[] = {"()Z", "()B", "()C", "()S", "()I", "()J", "()F", "()D"};
        FunctionHook boolean_hook([](Param &p) { p.setResult(JNI_TRUE); });
        FunctionHook byte_hook([](Param &p) { p.setResult(static_cast<jbyte>(9)); });
        FunctionHook char_hook([](Param &p) { p.setResult(static_cast<jchar>('Z')); });
        FunctionHook short_hook([](Param &p) { p.setResult(static_cast<jshort>(19)); });
        FunctionHook int_hook([](Param &p) { p.setResult(static_cast<jint>(99)); });
        FunctionHook long_hook([](Param &p) { p.setResult(static_cast<jlong>(199)); });
        FunctionHook float_hook([](Param &p) { p.setResult(299.5f); });
        FunctionHook double_hook([](Param &p) { p.setResult(399.5); });
        MethodHook *hooks[] = {&boolean_hook, &byte_hook,   &char_hook,  &short_hook,
                               &int_hook,    &long_hook,   &float_hook, &double_hook};
        hook::Unhook unhooks[8];
        for (int i = 0; i < 8; i++) unhooks[i] = t.Hook(names[i], returns[i], hooks[i]);
        const jboolean z = env->CallStaticBooleanMethod(t.clazz, t.Static("boolValue", "()Z"));
        const jbyte b = env->CallStaticByteMethod(t.clazz, t.Static("byteValue", "()B"));
        const jchar c = env->CallStaticCharMethod(t.clazz, t.Static("charValue", "()C"));
        const jshort s = env->CallStaticShortMethod(t.clazz, t.Static("shortValue", "()S"));
        const jint i = env->CallStaticIntMethod(t.clazz, t.Static("intValue", "()I"));
        const jlong j = env->CallStaticLongMethod(t.clazz, t.Static("longValue", "()J"));
        const jfloat f = env->CallStaticFloatMethod(t.clazz, t.Static("floatValue", "()F"));
        const jdouble d = env->CallStaticDoubleMethod(t.clazz, t.Static("doubleValue", "()D"));
        for (int k = 0; k < 8; k++) unhooks[k].unhook();
        r.Check("every return type comes back in the right register",
                z && b == 9 && c == 'Z' && s == 19 && i == 99 && j == 199 && f == 299.5f && d == 399.5,
                S(z) + " " + S(b) + " " + S(c) + " " + S(s) + " " + S(i) + " " + S(j) + " " + S(f) + " " + S(d));
    }
}

}  // namespace selftest
