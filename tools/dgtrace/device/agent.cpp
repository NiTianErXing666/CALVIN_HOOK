// dgtrace payload entry. Injected by CALVIN_HOOK's hook-inject into
// com.google.android.gms.unstable:
//
//   hook-inject -p <pid> -l libdgtrace.so -e dgtrace_agent_main \
//       -A "mode=capture dir=/data/data/com.google.android.gms/files/dgtrace"
//
// The thread the injector calls us on is the target's main thread, already
// attached to the VM. We install exactly one libart inline hook
// (JNIEnv::RegisterNatives) and then return; the hook and the swapped
// ArtMethod entries keep working.

#include <android/log.h>
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <jni.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

#include "dgtrace.h"
#include "hook_sdk.h"
#include "util.h"

namespace dgt {

JavaVM* g_vm = nullptr;

Config g_cfg;
std::string g_dir;
uint64_t g_base = 0;
uint64_t g_end = 0;

}  // namespace dgt

extern "C" __attribute__((visibility("default"))) void dgtrace_agent_main(void* arg) {
    using namespace dgt;
    std::string err;
    if (!ParseConfig(static_cast<const char*>(arg), &g_cfg, &err)) {
        __android_log_print(ANDROID_LOG_ERROR, "dgtrace", "config: %s", err.c_str());
        return;
    }
    g_dir = g_cfg.dir;
    if (!EnsureDir(g_dir)) {
        __android_log_print(ANDROID_LOG_ERROR, "dgtrace", "mkdir %s failed", g_dir.c_str());
        return;
    }
    InitLog();
    Log("start pid=%d tid=%d mode=%s dir=%s", getpid(), Tid(), g_cfg.mode.c_str(),
        g_dir.c_str());
    {
        std::ifstream f("/proc/self/maps");
        std::string line;
        int hits = 0;
        while (std::getline(f, line) && hits < 4) {
            if (line.find("the.apk") != std::string::npos) {
                Log("maps@start: %s", line.c_str());
                ++hits;
            }
        }
        if (hits == 0) Log("maps@start: no the.apk mapping yet");
    }

    void* sym = dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
    Log("dlsym(RTLD_DEFAULT) JNI_GetCreatedJavaVMs=%p", sym);
    if (sym == nullptr) {
        void* h = dlopen("libart.so", RTLD_NOW | RTLD_NOLOAD);
        Log("dlopen(libart.so,NOLOAD)=%p err=%s", h, dlerror() ? "yes" : "no");
        if (h != nullptr) sym = dlsym(h, "JNI_GetCreatedJavaVMs");
        if (sym != nullptr) Log("dlsym(libart handle)=%p", sym);
    }
    if (sym == nullptr) {
        sym = ResolveDynsym("libnativehelper.so", "JNI_GetCreatedJavaVMs");
        Log("ResolveDynsym(libnativehelper)=%p", sym);
    }
    if (sym == nullptr) {
        sym = ResolveDynsym("libart.so", "JNI_GetCreatedJavaVMs");
        Log("ResolveDynsym(libart)=%p", sym);
    }
    if (sym == nullptr) {
        // The process was just forked; libart may not be visible to the
        // resolver yet. Poll from a helper thread: by the time DroidGuard's
        // the.apk is loaded, the resolver works (dgcall resolves it inside
        // the first init call the same way).
        Log("VM symbol not visible yet; starting poll thread");
        pthread_t th;
        pthread_create(&th, nullptr, +[](void*) -> void* {
            for (int i = 0; i < 300; ++i) {
                void* p = ResolveDynsym("libnativehelper.so", "JNI_GetCreatedJavaVMs");
                if (p == nullptr) p = ResolveDynsym("libart.so", "JNI_GetCreatedJavaVMs");
                if (p == nullptr) p = dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
                if (p != nullptr) {
                    auto fn = reinterpret_cast<jint (*)(JavaVM**, jsize, jsize*)>(p);
                    JavaVM* vm2 = nullptr;
                    jsize n = 0;
                    if (fn(&vm2, 1, &n) == JNI_OK && vm2 != nullptr) {
                        JNIEnv* e2 = nullptr;
                        bool attached = false;
                        if (vm2->GetEnv(reinterpret_cast<void**>(&e2), JNI_VERSION_1_6) != JNI_OK ||
                            e2 == nullptr) {
                            if (vm2->AttachCurrentThread(&e2, nullptr) == JNI_OK && e2 != nullptr) {
                                attached = true;
                            }
                        }
                        if (e2 != nullptr) {
                            dgt::Log("late VM resolved after %d ms", i * 100);
                            // h_init's async replay reads g_vm; without this the
                            // late-resolution path silently dropped every replay.
                            dgt::g_vm = vm2;
                            dgt::InstallArtHooks(e2);
                            if (attached) vm2->DetachCurrentThread();
                            return nullptr;
                        }
                    }
                }
                usleep(100 * 1000);
            }
            dgt::Log("late VM resolve timed out");
            return nullptr;
        }, nullptr);
        pthread_detach(th);
        return;
    }
    typedef jint (*GetVMs)(JavaVM**, jsize, jsize*);
    JavaVM* vm = nullptr;
    jsize count = 0;
    if (reinterpret_cast<GetVMs>(sym)(&vm, 1, &count) != JNI_OK || count == 0 || vm == nullptr) {
        Log("no JavaVM");
        return;
    }
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || env == nullptr) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || env == nullptr) {
            Log("attach failed");
            return;
        }
        attached = true;
    }
    g_vm = vm;
    Log("env=%p attached=%d vm=%p", static_cast<void*>(env), attached ? 1 : 0,
        static_cast<void*>(vm));

    if (g_cfg.mode == "noop") {
        Log("noop: payload mapped, no hooks installed");
        return;
    }
    if (!InstallArtHooks(env)) {
        Log("InstallArtHooks failed");
        return;
    }
    Log("ready (hook installed; waiting for DroidGuard.RegisterNatives)");
}
