#include "selftest_java_hook.h"

namespace selftest {

// Exceptions, synchronization, constructors, invocation and callback bookkeeping.
void RunControl(Report &r, JNIEnv *env, const Target &t) {
    {
        const jfieldID counter = env->GetStaticFieldID(t.clazz, "counter", "I");
        FunctionHook skip([](Param &p) { p.skipOriginal(); });
        const hook::Unhook unhook = t.Hook("nothing", "(I)V", &skip);
        env->SetStaticIntField(t.clazz, counter, 0);
        env->CallStaticVoidMethod(t.clazz, t.Static("nothing", "(I)V"), 5);
        const jint skipped = env->GetStaticIntField(t.clazz, counter);
        unhook.unhook();
        env->CallStaticVoidMethod(t.clazz, t.Static("nothing", "(I)V"), 5);
        const jint restored = env->GetStaticIntField(t.clazz, counter);
        r.Check("void method, original skipped", skipped == 0 && restored == 5);
    }
    {
        const jmethodID method = t.Static("thrower", "()I");
        std::string message;
        FunctionHook rethrow(nullptr, [&](Param &p) {
            if (!p.hasThrowable()) {
                message = "nothing";
                return;
            }
            const jclass clazz = env->GetObjectClass(p.getThrowable());
            const jstring text = static_cast<jstring>(
                env->CallObjectMethod(p.getThrowable(), env->GetMethodID(clazz, "getMessage", "()Ljava/lang/String;")));
            message = Utf8(env, text);
        });
        hook::Unhook unhook = t.Hook("thrower", "()I", &rethrow);
        env->CallStaticIntMethod(t.clazz, method);
        const bool thrown_first = env->ExceptionCheck();
        env->ExceptionClear();
        unhook.unhook();

        FunctionHook swallow(nullptr, [](Param &p) {
            p.clearThrowable();
            p.setResult(7);
        });
        unhook = t.Hook("thrower", "()I", &swallow);
        const jint second = env->CallStaticIntMethod(t.clazz, method);
        const bool thrown_second = env->ExceptionCheck();
        env->ExceptionClear();
        unhook.unhook();
        r.Check("exception of the original: rethrown by default, can be swallowed in after()",
                thrown_first && !thrown_second && second == 7 && message == "original", message);
    }
    {
        FunctionHook block([](Param &p) { p.setThrowable("java/lang/UnsupportedOperationException", "blocked"); });
        const hook::Unhook unhook = t.Hook("computeValue", kInt2, &block);
        env->CallStaticIntMethod(t.clazz, t.Static("computeValue", kInt2), 1, 2);
        const jthrowable thrown = static_cast<jthrowable>(env->ExceptionOccurred());
        env->ExceptionClear();
        jclass expected = env->FindClass("java/lang/UnsupportedOperationException");
        const bool right_type = thrown && env->IsInstanceOf(thrown, expected);
        unhook.unhook();
        r.Check("setThrowable from before() replaces the call", right_type);
    }
    {
        FunctionHook hook(nullptr, [](Param &p) { p.setResult(p.resultInt() + 100); });
        const hook::Unhook unhook = t.Hook("synced", "(I)I", &hook);
        const jint hooked = env->CallStaticIntMethod(t.clazz, t.Static("synced", "(I)I"), 1);
        unhook.unhook();
        r.Check("synchronized method", hooked == 102, "hooked=" + S(hooked));
    }
    {
        jobject seen = nullptr;
        FunctionHook hook([](Param &p) { p.setArg(0, 42); }, [&](Param &p) { seen = p.thisObject; });
        const auto unhooks = HookBridge::hookAllConstructors(env, t.clazz, &hook);
        const jobject instance = env->NewObject(t.clazz, env->GetMethodID(t.clazz, "<init>", "(I)V"), 5);
        const jfieldID tag_field = env->GetFieldID(t.clazz, "tag", "I");
        const jint tag = env->GetIntField(instance, tag_field);
        for (auto &unhook : unhooks) unhook.unhook();
        const jobject plain = env->NewObject(t.clazz, env->GetMethodID(t.clazz, "<init>", "(I)V"), 5);
        const jint restored = env->GetIntField(plain, tag_field);
        r.Check("constructor: args rewritten before, thisObject available after",
                unhooks.size() == 1 && tag == 42 && seen && restored == 5,
                "tag=" + S(tag) + " restored=" + S(restored));
    }
    {
        FunctionHook hook([](Param &p) { p.setResult(9999); });
        const hook::Unhook unhook = t.Hook("computeValue", kInt2, &hook);
        jvalue args[2];
        args[0].i = 10;
        args[1].i = 20;
        const jvalue original =
            HookBridge::invokeOriginal(env, t.clazz, t.Static("computeValue", kInt2), nullptr, args);
        const jint hooked = CallInt(env, t, "computeValue", 10, 20);
        unhook.unhook();
        r.Check("invokeOriginal bypasses the hook", original.i == 30 && hooked == 9999);
    }
    {
        FunctionHook hook(nullptr, [](Param &p) { p.setResult(p.resultInt() + 1000); });
        const auto unhooks = HookBridge::hookAllMethods(env, t.clazz, "over", &hook);
        const jint one = env->CallStaticIntMethod(t.clazz, t.Static("over", "(I)I"), 1);
        const jint two = CallInt(env, t, "over", 1, 2);
        for (auto &unhook : unhooks) unhook.unhook();
        r.Check("hookAllMethods covers both overloads", unhooks.size() == 2 && one == 1001 && two == 1003);
    }
    {
        FunctionHook hook(nullptr, [](Param &p) { p.setResult(p.resultInt() + 1000); });
        const hook::Unhook unhook = t.Hook("computeValue", kInt2, &hook);
        jclass targets = env->FindClass("com/io/hook/NativeHookTargets");
        jclass class_class = env->FindClass("java/lang/Class");
        jclass integer = env->FindClass("java/lang/Integer");
        jclass object_class = env->FindClass("java/lang/Object");
        jclass method_class = env->FindClass("java/lang/reflect/Method");
        const jclass int_type = static_cast<jclass>(env->GetStaticObjectField(
            integer, env->GetStaticFieldID(integer, "TYPE", "Ljava/lang/Class;")));
        const jmethodID box = env->GetMethodID(integer, "<init>", "(I)V");
        const jobjectArray types = env->NewObjectArray(2, class_class, int_type);
        const jstring name = env->NewStringUTF("computeValue");
        const jobject method = env->CallObjectMethod(
            targets,
            env->GetMethodID(class_class, "getDeclaredMethod", "(Ljava/lang/String;[Ljava/lang/Class;)Ljava/lang/reflect/Method;"),
            name, types);
        const jobjectArray args = env->NewObjectArray(2, object_class, nullptr);
        env->SetObjectArrayElement(args, 0, env->NewObject(integer, box, 1));
        env->SetObjectArrayElement(args, 1, env->NewObject(integer, box, 2));
        const jobject result = env->CallObjectMethod(
            method, env->GetMethodID(method_class, "invoke", "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;"), nullptr, args);
        const jint through_reflection = env->CallIntMethod(result, env->GetMethodID(integer, "intValue", "()I"));
        unhook.unhook();
        r.Check("call through Method.invoke hits the hook", through_reflection == 1003,
                "result=" + S(through_reflection));
    }
    {
        std::string order;
        FunctionHook high([&](Param &) { order += "hb"; }, [&](Param &) { order += "ha"; }, MethodHook::PRIORITY_HIGHEST);
        FunctionHook low([&](Param &) { order += "lb"; }, [&](Param &) { order += "la"; }, MethodHook::PRIORITY_LOWEST);
        const hook::Unhook first = t.Hook("computeValue", kInt2, &low);
        const hook::Unhook second = t.Hook("computeValue", kInt2, &high);
        const jint value = CallInt(env, t, "computeValue", 1, 2);
        first.unhook();
        const jint one_left = CallInt(env, t, "computeValue", 1, 2);
        second.unhook();
        r.Check("callbacks run in priority order; removing one keeps the other",
                order == "hblblahahbha" && value == 3 && one_left == 3, order);
    }
    {
        FunctionHook hook([](Param &) { throw std::runtime_error("callback bug"); });
        const hook::Unhook unhook = t.Hook("computeValue", kInt2, &hook);
        const jint value = CallInt(env, t, "computeValue", 1, 2);
        const bool thrown = env->ExceptionCheck();
        env->ExceptionClear();
        unhook.unhook();
        r.Check("C++ exception in before() is skipped", value == 3 && !thrown);
    }
    {
        hook::Unhook *handle = nullptr;
        FunctionHook hook([&](Param &) { handle->unhook(); });
        hook::Unhook unhook = t.Hook("computeValue", kInt2, &hook);
        handle = &unhook;
        const jint value = CallInt(env, t, "computeValue", 1, 2);
        const bool still = HookBridge::isHooked(env, t.clazz, t.Static("computeValue", kInt2));
        r.Check("a callback can unhook itself", value == 3 && !still);
    }
    {
        FunctionHook hook(nullptr, [](Param &p) { p.setResult(p.resultInt() + 1000); });
        int wrong = 0;
        for (int i = 0; i < 100; i++) {
            hook::Unhook unhook = t.Hook("computeValue", kInt2, &hook);
            if (CallInt(env, t, "computeValue", 1, 2) != 1003) wrong++;
            unhook.unhook();
            if (CallInt(env, t, "computeValue", 1, 2) != 3) wrong++;
        }
        r.Check("hook / unhook 100 times", wrong == 0, "wrong=" + S(wrong));
    }
}

}  // namespace selftest
