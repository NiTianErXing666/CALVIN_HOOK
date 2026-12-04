// qtrace agent entry. The injector dlopens libqtrace.so and calls this export
// (see CALVIN_HOOK app/src/main/cpp/injector). The optional argument is a
// config file path; the default is /data/local/tmp/qtrace.cfg.

#include <android/log.h>
#include <jni.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "config.h"
#include "dispatcher.h"
#include "hook_sdk.h"
#include "symbols.h"
#include "target.h"

#define QLOG(...) __android_log_print(ANDROID_LOG_INFO, "qtrace", __VA_ARGS__)

namespace {

constexpr const char* kDefaultConfig = "/data/local/tmp/qtrace.cfg";

JavaVM* g_vm = nullptr;

JNIEnv* AttachEnv() {
    // JNI_GetCreatedJavaVMs lives in libart.so and is not linked into us.
    void* sym = HookResolveSymbol("libart.so", "JNI_GetCreatedJavaVMs");
    if (sym == nullptr) return nullptr;
    typedef jint (*GetVMs)(JavaVM**, jsize, jsize*);
    JavaVM* vm = nullptr;
    jsize count = 0;
    if (reinterpret_cast<GetVMs>(sym)(&vm, 1, &count) != JNI_OK || count == 0) return nullptr;
    // The injected thread may already be attached (typically the main thread):
    // detaching it would tear down state ART still uses. Only remember threads
    // that we attached ourselves.
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK && env != nullptr) {
        return env;
    }
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    g_vm = vm;
    return env;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) void qtrace_agent_main(void* arg) {
    const char* path = (arg != nullptr && *static_cast<const char*>(arg) != '\0')
                           ? static_cast<const char*>(arg)
                           : kDefaultConfig;

    qtrace::Config cfg;
    std::string err;
    // The argument is either a config file or inline "key = value" text. Apps
    // cannot read /data/local/tmp, so the injector may pass the text itself.
    const bool inline_config = std::strchr(path, '=') != nullptr || std::strchr(path, '\n') != nullptr;
    const bool loaded = inline_config ? qtrace::LoadConfigText(path, &cfg, &err)
                                      : qtrace::LoadConfig(path, &cfg, &err);
    if (!loaded) {
        QLOG("config error: %s", err.c_str());
        return;
    }

    qtrace::Symbolizer* sym = &qtrace::Globals()->symbols;
    sym->Refresh();

    qtrace::Target target;
    if (!qtrace::ResolveTarget(cfg, sym, &target, &err)) {
        QLOG("target error: %s", err.c_str());
        return;
    }

    if (!qtrace::StartTracer(cfg, target, &err)) {
        QLOG("start error: %s", err.c_str());
        return;
    }

    QLOG("tracing %s!%s (%p) in pid %d", target.module.c_str(), target.symbol.c_str(),
         reinterpret_cast<void*>(target.addr), getpid());
}

// Test hook: a native function with a JNI-style signature. It is traced like
// any other target; the selftest below calls it with a real JNIEnv and a real
// jstring so the JNI decoder path is exercised end to end.
extern "C" __attribute__((noinline, visibility("default"))) jint qtrace_test_jni_probe(
    JNIEnv* env, jclass, jstring name, jint value) {
    jint len = 0;
    if (env != nullptr && name != nullptr) len = env->GetStringLength(name);
    return value + 1 + len;
}

// Injected entry used by the device JNI self-test. `arg` is the trace output
// path (must be writable by the target process), e.g.
// /data/user/0/<pkg>/files/qtrace.jsonl.
extern "C" __attribute__((visibility("default"))) void qtrace_jni_selftest(void* arg) {
    const char* out = (arg != nullptr && *static_cast<const char*>(arg) != '\0')
                          ? static_cast<const char*>(arg)
                          : "/data/local/tmp/qtrace-jni.bin";

    JNIEnv* env = AttachEnv();
    if (env == nullptr) {
        QLOG("selftest: cannot attach to the Java VM");
        return;
    }

    qtrace::Config cfg;
    cfg.module = "libqtrace.so";
    cfg.addr = reinterpret_cast<uint64_t>(reinterpret_cast<void*>(&qtrace_test_jni_probe));
    cfg.have_addr = true;
    cfg.signature = "(Ljava/lang/String;I)I";
    cfg.mem = qtrace::MemMode::ReadWrite;
    cfg.regs = qtrace::RegsMode::Changes;
    cfg.strings = true;
    cfg.fp = true;
    cfg.out = out;
    cfg.format = qtrace::OutFormat::Bin;
    cfg.max_insns = 100000;
    cfg.max_mem = 50000;

    qtrace::Symbolizer* sym = &qtrace::Globals()->symbols;
    sym->Refresh();
    qtrace::Target target;
    std::string err;
    if (!qtrace::ResolveTarget(cfg, sym, &target, &err)) {
        QLOG("selftest: %s", err.c_str());
        return;
    }
    if (!qtrace::StartTracer(cfg, target, &err)) {
        QLOG("selftest: %s", err.c_str());
        return;
    }

    jstring s = env->NewStringUTF("hello jni");
    // Call through a volatile pointer: a direct call would be inlined and never
    // reach the patched entry.
    typedef jint (*ProbeFn)(JNIEnv*, jclass, jstring, jint);
    volatile ProbeFn fn = qtrace_test_jni_probe;
    const jint r = fn(env, nullptr, s, 41);
    qtrace_flush();
    QLOG("selftest: probe returned %d, trace at %s", static_cast<int>(r), out);
    env->DeleteLocalRef(s);
    if (g_vm != nullptr) g_vm->DetachCurrentThread();
}

