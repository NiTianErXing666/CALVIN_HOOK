#include "selftest_java_hook.h"

#include <pthread.h>

#include <atomic>

namespace selftest {

// Methods that are native to begin with.
void RunNative(Report &r, JNIEnv *env, const Target &t) {
    {
        FunctionHook hook([](Param &p) { p.setArg(0, p.argInt(0) + 1); },
                          [](Param &p) { p.setResult(p.resultInt() + 1000); });
        const jint plain = CallInt(env, t, "nativeSum", 1, 2);
        const hook::Unhook handle = t.Hook("nativeSum", kInt2, &hook);
        const jint hooked = CallInt(env, t, "nativeSum", 1, 2);
        const std::string flagged = Modifiers(env, t, "nativeSum");
        handle.unhook();
        const jint restored = CallInt(env, t, "nativeSum", 1, 2);
        const std::string plain_flags = Modifiers(env, t, "nativeSum");
        r.Check("hooking a native method: the original is reachable, its native flag stays",
                plain == 103 && handle && hooked == 1104 && restored == 103 &&
                    Contains(flagged, "|native") && Contains(plain_flags, "|native"),
                "plain=" + S(plain) + " hooked=" + S(hooked) + " restored=" + S(restored) +
                    " modifiers=" + flagged);
    }
    {
        // Taken from inside the native original: the frame of the hook must not show up as
        // a second "nativeTrace", and the method is native, so nothing may be rewritten.
        const jmethodID inside = t.Static("nativeTraceInside", "()Ljava/lang/String;");
        FunctionHook hook([](Param &) {});
        const hook::Unhook handle = t.Hook("nativeTrace", "()[Ljava/lang/StackTraceElement;", &hook);
        const jstring hooked_text = static_cast<jstring>(env->CallStaticObjectMethod(t.clazz, inside));
        const std::string hooked = Utf8(env, hooked_text);
        handle.unhook();
        const jstring plain_text = static_cast<jstring>(env->CallStaticObjectMethod(t.clazz, inside));
        const std::string plain = Utf8(env, plain_text);
        const std::string frame = "com.io.hook.NativeHookTargets.nativeTrace:-2;";
        int hooked_frames = 0;
        for (size_t pos = hooked.find(frame); pos != std::string::npos; pos = hooked.find(frame, pos + 1))
            hooked_frames++;
        int plain_frames = 0;
        for (size_t pos = plain.find(frame); pos != std::string::npos; pos = plain.find(frame, pos + 1))
            plain_frames++;
        r.Check("trace taken inside a hooked native method shows it once, as native",
                handle && hooked_frames == 1 && plain_frames == 1 && hooked == plain,
                "hooked=" + S(hooked_frames) + " plain=" + S(plain_frames));
        env->DeleteLocalRef(hooked_text);
        env->DeleteLocalRef(plain_text);
    }
}

namespace {

struct Worker {
    JavaVM *vm;
    jclass clazz;
    jmethodID static_method;
    jmethodID instance_method;
    jobject watched;  // a global ref
    std::atomic<bool> *stop;
    std::atomic<int> *calls;
    std::atomic<int> *wrong;
};

// Every result has to be the original's, or the original's plus what a hook adds.
void *Hammer(void *raw) {
    const Worker &w = *static_cast<Worker *>(raw);
    JNIEnv *env = nullptr;
    if (w.vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    while (!w.stop->load()) {
        const jint static_value = env->CallStaticIntMethod(w.clazz, w.static_method, 1, 2);
        const jint instance_value = env->CallIntMethod(w.watched, w.instance_method, 1);
        const bool ok = (static_value == 3 || static_value == 1003) &&
                        (instance_value == 101 || instance_value == 1101 || instance_value == 5101);
        if (!ok) w.wrong->fetch_add(1);
        w.calls->fetch_add(1);
    }
    w.vm->DetachCurrentThread();
    return nullptr;
}

}  // namespace

// Threads call two methods while another keeps hooking and unhooking them.
void RunStress(Report &r, JNIEnv *env, const Target &t) {
    JavaVM *vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK || !vm) {
        r.Check("4 threads call the methods while they are hooked and unhooked 30 times", false, "no VM");
        return;
    }
    const jclass clazz = static_cast<jclass>(env->NewGlobalRef(t.clazz));
    const jmethodID static_method = t.Static("computeValue", kInt2);
    const jmethodID instance_method = env->GetMethodID(t.clazz, "tagValue", "(I)I");
    const jmethodID constructor = env->GetMethodID(t.clazz, "<init>", "(I)V");
    const jobject created = env->NewObject(clazz, constructor, 1);
    const jobject watched = env->NewGlobalRef(created);
    env->DeleteLocalRef(created);

    std::atomic<bool> stop{false};
    std::atomic<int> calls{0};
    std::atomic<int> wrong{0};
    const Worker worker{vm, clazz, static_method, instance_method, watched, &stop, &calls, &wrong};
    pthread_t threads[4];
    int started = 0;
    for (; started < 4; started++) {
        if (pthread_create(&threads[started], nullptr, Hammer, const_cast<Worker *>(&worker)) != 0) break;
    }

    FunctionHook bump(nullptr, [](Param &p) { p.setResult(p.resultInt() + 1000); });
    FunctionHook on_watched(nullptr, [](Param &p) { p.setResult(p.resultInt() + 5000); });
    int rounds = 0;
    for (int round = 0; round < 30; round++) {
        const hook::Unhook all = HookBridge::hook(env, clazz, static_method, &bump);
        const hook::Unhook one = HookBridge::hookInstance(env, watched, instance_method, &on_watched);
        usleep(3000);
        all.unhook();
        usleep(1000);
        one.unhook();
        usleep(3000);
        if (all && one) rounds++;
    }
    stop.store(true);
    for (int i = 0; i < started; i++) pthread_join(threads[i], nullptr);

    const bool left_hooked = HookBridge::isHooked(env, clazz, static_method) ||
                             HookBridge::isHooked(env, clazz, instance_method);
    r.Check("4 threads call the methods while they are hooked and unhooked 30 times",
            started == 4 && rounds == 30 && wrong == 0 && calls > 1000 && !left_hooked,
            "threads=" + S(started) + " rounds=" + S(rounds) + " calls=" + S(calls.load()) +
                " wrong=" + S(wrong.load()));

    // The native flag goes back once the last call that came in through the JNI trampoline
    // has left it, which may be a moment after the last unhook.
    std::string flags;
    for (int i = 0; i < 100; i++) {
        flags = Modifiers(env, t, "computeValue");
        if (Contains(flags, "not-native")) break;
        usleep(20000);
    }
    r.Check("after the load, the method is a plain Java method again", Contains(flags, "not-native"), flags);

    env->DeleteGlobalRef(watched);
    env->DeleteGlobalRef(clazz);
}

}  // namespace selftest
