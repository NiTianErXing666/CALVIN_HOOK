#include "selftest_java_hook.h"

namespace selftest {

namespace {

jobject NewTarget(JNIEnv *env, const Target &t, jint tag) {
    return env->NewObject(t.clazz, env->GetMethodID(t.clazz, "<init>", "(I)V"), tag);
}

// Instance hooks hold their receiver weakly; this is what clears one.
void CollectGarbage(JNIEnv *env) {
    jclass system = env->FindClass("java/lang/System");
    const jmethodID gc = env->GetStaticMethodID(system, "gc", "()V");
    jclass object_class = env->FindClass("java/lang/Object");
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 64; i++) {
            // Large enough that the collector has to work between allocations.
            env->DeleteLocalRef(env->NewObjectArray(20000, object_class, nullptr));
        }
        env->CallStaticVoidMethod(system, gc);
    }
    env->DeleteLocalRef(object_class);
    env->DeleteLocalRef(system);
}

}  // namespace

// The receiver: hooks bound to one instance, and sending the original to another object.
void RunReceiver(Report &r, JNIEnv *env, const Target &t) {
    const jmethodID method = env->GetMethodID(t.clazz, "tagValue", "(I)I");
    {
        jobject first = NewTarget(env, t, 1);
        jobject second = NewTarget(env, t, 7);
        int on_first = 0;
        int on_second = 0;
        FunctionHook hook(nullptr, [&](Param &p) {
            env->IsSameObject(p.thisObject, first) ? on_first++ : on_second++;
            p.setResult(p.resultInt() + 1000);
        });
        const hook::Unhook handle = HookBridge::hookInstance(env, first, method, &hook);
        const jint a = env->CallIntMethod(first, method, 21);
        const jint b = env->CallIntMethod(second, method, 21);
        const bool flagged = HookBridge::isHooked(env, t.clazz, method);
        handle.unhook();
        const jint a_plain = env->CallIntMethod(first, method, 21);
        const jint b_plain = env->CallIntMethod(second, method, 21);
        r.Check("instance hook: only calls on that object reach the callback",
                handle && handle.hasReceiver() && a == 1121 && b == 721 && on_first == 1 && on_second == 0 &&
                    flagged && !handle.isHooked() && a_plain == 121 && b_plain == 721,
                "a=" + S(a) + " b=" + S(b) + " callbacks=" + S(on_first) + "/" + S(on_second));
        env->DeleteLocalRef(first);
        env->DeleteLocalRef(second);
    }
    {
        jobject first = NewTarget(env, t, 2);
        FunctionHook hook(nullptr, [](Param &p) { p.setResult(p.resultInt() + 1000); });
        const hook::Unhook by_name = HookBridge::hookInstance(env, first, "tagValue", "(I)I", &hook);
        const jint hooked = env->CallIntMethod(first, method, 5);
        by_name.unhook();
        const hook::Unhook on_static = HookBridge::hookInstance(env, first, t.Static("computeValue", kInt2), &hook);
        const hook::Unhook on_constructor =
            HookBridge::hookInstance(env, first, env->GetMethodID(t.clazz, "<init>", "(I)V"), &hook);
        const hook::Unhook on_missing = HookBridge::hookInstance(env, first, "noSuchMethod", "()V", &hook);
        r.Check("instance hook by name; static methods, constructors and unknown names are refused",
                by_name && hooked == 1205 && !on_static && !on_constructor && !on_missing,
                "hooked=" + S(hooked));
        env->DeleteLocalRef(first);
    }
    {
        jobject first = NewTarget(env, t, 1);
        jobject second = NewTarget(env, t, 7);
        // In after() the higher priority runs last: the instance hook gets the final word.
        FunctionHook every_call(nullptr, [](Param &p) { p.setResult(p.resultInt() + 100); });
        FunctionHook one_object(nullptr, [](Param &p) { p.setResult(p.resultInt() * 2); },
                                MethodHook::PRIORITY_HIGHEST);
        const hook::Unhook all = t.Hook("tagValue", "(I)I", &every_call);
        const hook::Unhook one = HookBridge::hookInstance(env, first, method, &one_object);
        const jint a = env->CallIntMethod(first, method, 21);
        const jint b = env->CallIntMethod(second, method, 21);
        one.unhook();
        const bool still_hooked = HookBridge::isHooked(env, t.clazz, method);
        const jint a_rest = env->CallIntMethod(first, method, 21);
        all.unhook();
        const jint b_rest = env->CallIntMethod(second, method, 21);
        r.Check("an instance hook and a class-wide hook share the method",
                all && one && a == 442 && b == 821 && still_hooked && a_rest == 221 && b_rest == 721,
                "a=" + S(a) + " b=" + S(b) + " after=" + S(a_rest) + "/" + S(b_rest));
        env->DeleteLocalRef(first);
        env->DeleteLocalRef(second);
    }
    {
        int hits = 0;
        FunctionHook hook([&](Param &) { hits++; });
        hook::Unhook handle;
        {
            jobject temporary = NewTarget(env, t, 3);
            handle = HookBridge::hookInstance(env, temporary, method, &hook);
            env->DeleteLocalRef(temporary);
        }
        CollectGarbage(env);
        jobject other = NewTarget(env, t, 4);
        const jint untouched = env->CallIntMethod(other, method, 1);
        const bool listed = handle.isHooked();
        handle.unhook();  // the weak reference behind it may be cleared by now
        const bool gone = !HookBridge::isHooked(env, t.clazz, method);
        r.Check("a collected receiver: other objects unaffected, the handle still unhooks",
                handle && untouched == 401 && hits == 0 && listed && !handle.isHooked() && gone,
                "untouched=" + S(untouched));
        env->DeleteLocalRef(other);
    }
    {
        jobject first = NewTarget(env, t, 1);
        jobject second = NewTarget(env, t, 7);
        bool same_after = false;
        FunctionHook redirect(
            [&](Param &p) {
                if (env->IsSameObject(p.thisObject, first)) p.setThisObject(second);
            },
            // thisObject is only valid inside the callback: compare here.
            [&](Param &p) { same_after = same_after || env->IsSameObject(p.thisObject, second); });
        const hook::Unhook handle = t.Hook("tagValue", "(I)I", &redirect);
        const jint a = env->CallIntMethod(first, method, 21);
        const jint b = env->CallIntMethod(second, method, 21);
        handle.unhook();
        const bool same = same_after;
        r.Check("setThisObject: the original runs on the other object",
                handle && a == 721 && b == 721 && same, "a=" + S(a) + " b=" + S(b));
        env->DeleteLocalRef(first);
        env->DeleteLocalRef(second);
    }
    {
        jobject first = NewTarget(env, t, 1);
        FunctionHook to_null([](Param &p) { p.setThisObject(nullptr); });
        const hook::Unhook handle = HookBridge::hookInstance(env, first, method, &to_null);
        env->CallIntMethod(first, method, 21);
        const jthrowable thrown = static_cast<jthrowable>(env->ExceptionOccurred());
        env->ExceptionClear();
        jclass expected = env->FindClass("java/lang/NullPointerException");
        const bool right_type = thrown && env->IsInstanceOf(thrown, expected);
        handle.unhook();
        const jint restored = env->CallIntMethod(first, method, 21);
        r.Check("setThisObject(null) throws NullPointerException instead of running the original",
                right_type && restored == 121, "restored=" + S(restored));
        env->DeleteLocalRef(expected);
        env->DeleteLocalRef(thrown);
        env->DeleteLocalRef(first);
    }
    {
        const jfieldID tag_field = env->GetFieldID(t.clazz, "tag", "I");
        jobject target = NewTarget(env, t, 9);
        jint before_tag = -1;
        jint after_tag = -1;
        int wrong_kind = 0;
        FunctionHook probe(
            [&](Param &p) {
                if (p.isStatic()) wrong_kind++;
                before_tag = env->GetIntField(p.thisObject, tag_field);
            },
            [&](Param &p) { after_tag = env->GetIntField(p.thisObject, tag_field); });
        FunctionHook static_probe([&](Param &p) {
            if (!p.isStatic() || p.thisObject) wrong_kind++;
        });
        const hook::Unhook one = HookBridge::hookInstance(env, target, method, &probe);
        const hook::Unhook stat = t.Hook("computeValue", kInt2, &static_probe);
        const jint value = env->CallIntMethod(target, method, 1);
        const jint plain = CallInt(env, t, "computeValue", 1, 2);
        one.unhook();
        stat.unhook();
        r.Check("thisObject is usable in before() and after(); isStatic() tells the two apart",
                value == 901 && plain == 3 && before_tag == 9 && after_tag == 9 && wrong_kind == 0,
                "tags=" + S(before_tag) + "/" + S(after_tag));
        env->DeleteLocalRef(target);
    }
    {
        std::string seen;
        FunctionHook bound([&](Param &p) {
            p.setArg(99, 5);
            p.setArg(0, p.argInt(7) + 1);
            seen = S(p.argInt(99)) + "," + S(p.argLong(99)) + "," + S(p.argDouble(99)) + "," +
                   (p.argObject(99) ? "obj" : "null") + "," + (p.argType(3) ? "type" : "none");
        });
        const hook::Unhook handle = t.Hook("computeValue", kInt2, &bound);
        const jint value = CallInt(env, t, "computeValue", 1, 2);
        handle.unhook();
        r.Check("argument access past the end reads zero and writes nothing", value == 3 && seen == "0,0,0,null,none",
                "value=" + S(value) + " seen=" + seen);
    }
}

}  // namespace selftest
