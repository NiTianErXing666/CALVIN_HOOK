#include <jni.h>
#include <dlfcn.h>
#include <android/log.h>

typedef void (*AgentMain)(void *);

__attribute__((constructor)) static void StartTracer(void) {
    void *h = dlopen("/data/local/tmp/libqtrace.so", RTLD_NOW);
    if (h == NULL) {
        __android_log_print(ANDROID_LOG_INFO, "jnitest", "dlopen qtrace: %s", dlerror());
        return;
    }
    AgentMain start = (AgentMain)dlsym(h, "qtrace_agent_main");
    if (start != NULL) {
        start("/data/local/tmp/qtrace.cfg");
    } else {
        __android_log_print(ANDROID_LOG_INFO, "jnitest", "no qtrace_agent_main");
    }
}

JNIEXPORT jint JNICALL Java_JniTest_nativeProbe(JNIEnv *env, jclass cls, jstring name, jint value) {
    const char *s = (*env)->GetStringUTFChars(env, name, NULL);
    jint len = (*env)->GetStringLength(env, name);
    if (s != NULL) (*env)->ReleaseStringUTFChars(env, name, s);
    return value + 1 + len;
}

JNIEXPORT jstring JNICALL Java_JniTest_nativeName(JNIEnv *env, jclass cls) {
    return (*env)->NewStringUTF(env, "from native");
}
