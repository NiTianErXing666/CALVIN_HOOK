#include <android/log.h>
#include <cstdarg>
#include <jni.h>
#include <pthread.h>
#include <unistd.h>

#include "hook_java.h"
#include "hook_sdk.h"

// Entry point for an injector (see injector/), in the role of frida's
// frida_agent_main: dlopen() does not run JNI_OnLoad, so the engine starts from here.

namespace {

// Always printed, whatever the build type: this is the only trace an injected payload leaves.
void Status(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    __android_log_vprint(ANDROID_LOG_INFO, "HookAgent", format, ap);
    va_end(ap);
}

// Runs on a fresh thread that has no Java frames of its own: JNI treats such a
// thread as trusted, which is what init() needs to read hidden members.
void *Start(void *) {
    Status("starting in pid %d", getpid());
    // dlsym cannot see libart.so from the namespace an injected library lands in; the
    // SDK's resolver reads its symbol table instead.
    using GetCreatedVMs = jint (*)(JavaVM **, jsize, jsize *);
    const auto get_created_vms =
        reinterpret_cast<GetCreatedVMs>(HookResolveSymbol("libart.so", "JNI_GetCreatedJavaVMs"));

    JavaVM *vm = nullptr;
    jsize count = 0;
    if (!get_created_vms || get_created_vms(&vm, 1, &count) != JNI_OK || count < 1 || !vm) {
        Status("no Java VM in this process, nothing to start");
        return nullptr;
    }

    JNIEnv *env = nullptr;
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
        Status("cannot attach to the VM");
        return nullptr;
    }
    const bool started = hook::HookBridge::init(env);
    Status("engine %s", started ? "started" : "FAILED to start");
    vm->DetachCurrentThread();
    return nullptr;
}

}  // namespace

// Returns at once; the engine comes up on its own thread.
extern "C" __attribute__((visibility("default"))) void hook_agent_main() {
    pthread_t thread;
    if (pthread_create(&thread, nullptr, Start, nullptr) != 0) {
        Status("cannot start its thread");
        return;
    }
    pthread_detach(thread);
}
