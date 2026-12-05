#include "dispatcher.h"

#include <android/log.h>
#include <jni.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdlib>

#define QLOG(...) __android_log_print(ANDROID_LOG_INFO, "qtrace", __VA_ARGS__)

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>

#include "callbacks.h"
#include "hook_sdk.h"
#include "values.h"
#include "session.h"
#include "thunk.h"
#include "vm.h"
#include "values.h"

namespace qtrace {

// Defined in entry.S.
extern "C" void qtrace_entry_common();

namespace {

GlobalState g_state;
std::atomic<bool> g_ready{false};
std::atomic<int> g_threads{0};
std::mutex g_start_mutex;

thread_local std::unique_ptr<Session> t_session;
thread_local void* t_stack = nullptr;
thread_local bool t_session_failed = false;
thread_local uint8_t t_stack_fallback[64 * 1024];

// Keeps g_threads honest when a traced thread exits.
struct ThreadCountGuard {
    bool counted = false;
    ~ThreadCountGuard() {
        if (counted) g_threads.fetch_sub(1);
    }
};
thread_local ThreadCountGuard t_guard;

Session* GetSession(const TargetDesc* desc) {
    if (!g_ready.load(std::memory_order_acquire)) return nullptr;
    if (t_session != nullptr) return t_session.get();
    if (t_session_failed) return nullptr;
    const int slot = g_threads.fetch_add(1);
    if (slot >= g_state.config.max_threads) {
        g_threads.fetch_sub(1);
        return nullptr;
    }

    auto s = std::make_unique<Session>();
    s->cfg = &g_state.config;
    s->always_abs = &g_state.always_abs;
    s->desc = desc;
    s->sym = &g_state.symbols;
    s->writer = std::make_unique<Writer>();
    std::string err;
    if (!s->writer->Open(*s->cfg, getpid(), static_cast<int>(gettid()), &err)) {
        QLOG("writer: %s", err.c_str());
        t_session_failed = true;
        g_threads.fetch_sub(1);
        return nullptr;
    }
    s->vm = std::make_unique<ThreadVM>();
    if (!s->vm->Init(*s->cfg, *desc, s.get(), &err)) {
        QLOG("VM init failed: %s", err.c_str());
        s->writer->End("vm-init-failed", 0, 0, nullptr);
        t_session_failed = true;
        g_threads.fetch_sub(1);
        return nullptr;
    }
    s->writer->Meta(desc->module, desc->symbol, desc->signature,
                    s->cfg->extra_modules.c_str(), desc->module_base, desc->tramp,
                    static_cast<uint32_t>(desc->target_off), desc->patch_insns);
    if (!s->cfg->signature.empty()) {
        std::string jerr;
        s->jni_valid = s->jni.Parse(s->cfg->signature.c_str(), &jerr);
        if (!s->jni_valid) QLOG("bad signature: %s", jerr.c_str());
    }
    t_guard.counted = true;
    t_session = std::move(s);
    return t_session.get();
}


}  // namespace

GlobalState* Globals() { return &g_state; }

bool StartTracer(const Config& cfg, const Target& target, std::string* err) {
    std::lock_guard<std::mutex> lock(g_start_mutex);
    if (g_ready.load()) {
        *err = "qtrace is already started";
        return false;
    }

    g_state.config = cfg;
    g_state.target = target;
    g_state.symbols.Refresh();
    SetTraceBudget(cfg.max_bytes);

    TargetDesc& d = g_state.desc;
    std::memset(&d, 0, sizeof(d));
    d.target = target.addr;
    d.tramp = 0;
    d.module_base = target.module_base;
    d.target_off = target.module_base != 0 && target.addr >= target.module_base
                       ? target.addr - target.module_base
                       : 0;
    d.patch_insns = 1;  // the hook engine always relocates exactly one instruction
    // trace.always lists module-relative offsets; blocks are known by address.
    g_state.always_abs.clear();
    {
        const std::string& list = cfg.always;
        size_t pos = 0;
        while (pos < list.size()) {
            const size_t comma = list.find_first_of(", \t", pos);
            const std::string item = list.substr(pos, comma == std::string::npos ?
                                                 std::string::npos : comma - pos);
            char* parsed = nullptr;
            const uint64_t off = std::strtoull(item.c_str(), &parsed, 0);
            if (!item.empty() && parsed != item.c_str() && *parsed == 0 && target.module_base != 0) {
                g_state.always_abs.insert(target.module_base + off);
            }
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    d.ret_kind = target.ret_kind;
    std::snprintf(d.module, sizeof(d.module), "%s", target.module.c_str());
    std::snprintf(d.symbol, sizeof(d.symbol), "%s", target.symbol.c_str());
    std::snprintf(d.signature, sizeof(d.signature), "%s", cfg.signature.c_str());

    size_t thunk_size = 0;
    void* thunk = BuildEntryThunk(&d, reinterpret_cast<const void*>(&qtrace_entry_common),
                                  target.addr, &thunk_size);
    if (thunk == nullptr) {
        *err = "cannot allocate the entry thunk";
        return false;
    }

    // HookInstall publishes the trampoline before patching the entry, so pass
    // the descriptor field itself: a thread entering the thunk in that window
    // must never see tramp == 0.
    const int rc = HookInstall(reinterpret_cast<void*>(target.addr), thunk,
                               reinterpret_cast<void**>(&d.tramp));
    if (rc != 0) {
        *err = "HookInstall failed (" + std::to_string(rc) + ")";
        return false;
    }

    g_ready.store(true, std::memory_order_release);
    QLOG("hook installed: target=%p tramp=%p", reinterpret_cast<void*>(d.target),
         reinterpret_cast<void*>(d.tramp));
    return true;
}

void StopTracer() {
    if (!g_ready.exchange(false)) return;
    HookUninstall(reinterpret_cast<void*>(g_state.target.addr));
}

}  // namespace qtrace

// Called from entry.S before any stack switch. Returns the dispatch stack top
// for the outermost entry, or 0 when this call is reentrant (already inside a
// dispatch: stay on the current stack).
extern "C" void* qtrace_prepare_entry() {
    if (qtrace::t_session != nullptr && qtrace::t_session->depth > 0) return nullptr;
    return qtrace_thread_stack();
}

extern "C" void qtrace_flush() {
    if (qtrace::t_session != nullptr && qtrace::t_session->writer != nullptr) {
        qtrace::t_session->writer->Flush();
    }
}

extern "C" void* qtrace_thread_stack() {
    if (qtrace::t_stack != nullptr) return qtrace::t_stack;
    constexpr size_t kSize = 512 * 1024;
    void* p = mmap(nullptr, kSize, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p != MAP_FAILED) {
        qtrace::t_stack = reinterpret_cast<void*>((reinterpret_cast<uintptr_t>(p) + kSize) &
                                                  ~static_cast<uintptr_t>(15));
    } else {
        qtrace::t_stack = qtrace::t_stack_fallback + sizeof(qtrace::t_stack_fallback) - 16;
    }
    return qtrace::t_stack;
}

namespace {

bool JniExceptionPending(uint64_t env) {
    if (env == 0 || !qtrace::IsReadable(env, sizeof(void*))) return false;
    JNIEnv* jenv = reinterpret_cast<JNIEnv*>(env);
    return jenv->ExceptionCheck() == JNI_TRUE;
}

struct DepthGuard {
    int* depth;
    explicit DepthGuard(int* d) : depth(d) { ++*depth; }
    ~DepthGuard() { --*depth; }
};

}  // namespace

extern "C" qtrace::EntryCtx* qtrace_dispatch(qtrace::TargetDesc* desc,
                                             const qtrace::EntryCtx* in) {
    using namespace qtrace;
    static thread_local EntryCtx fallback;

    Session* s = GetSession(desc);
    if (s == nullptr) {
        fallback = *in;
        fallback.tramp = desc->tramp;
        fallback.action = kActionCallOrig;
        return &fallback;
    }

    // A call made from inside a traced function: run the original natively.
    // Its result context is separate: the suspended outer entry still needs
    // s->out untouched.
    if (s->depth > 0) {
        s->nested = *in;
        s->nested.tramp = desc->tramp;
        s->nested.action = kActionCallOrig;
        return &s->nested;
    }

    EntryCtx* out = &s->out;
    *out = *in;
    out->tramp = desc->tramp;
    out->action = kActionCallOrig;
    if (s->stopped) return out;

    // Increment before any JNI/JVM work so a re-entry during decoding also
    // takes the nested path.
    DepthGuard guard(&s->depth);

    const uint64_t env = out->x[0];
    const bool jni_ok = s->jni_valid && !JniExceptionPending(env);
    if (jni_ok) {
        std::vector<JniValue> vals;
        s->jni.DecodeArgs(reinterpret_cast<void*>(env), out->x, 9, &vals);
        s->writer->JniArgs(++s->calls, vals);
    }

    if (s->vm == nullptr || !s->vm->Run(*out, out)) {
        // Nothing was executed: the stub will run the original natively.
        static thread_local bool logged = false;
        if (!logged) {
            logged = true;
            QLOG("VM run failed; executing the target natively from now on");
        }
        out->action = kActionCallOrig;
        return out;
    }

    if (jni_ok && !JniExceptionPending(env)) {
        char rbuf[192] = {0};
        const uint64_t rv = (s->desc->ret_kind == kRetFloat || s->desc->ret_kind == kRetDouble)
                                ? out->q[0][0]
                                : out->x[0];
        if (s->jni.DecodeReturn(reinterpret_cast<void*>(env), rv, rbuf, sizeof(rbuf))) {
            s->writer->JniReturn(s->calls, rbuf);
        }
    }

    const char* reason = s->stopped ? s->stop_reason : "return";
    if (s->cfg->strings) {
        char text[80] = {0};
        if (DescribeValue(out->x[0], text, sizeof(text))) {
            s->writer->End(reason, s->insns, out->x[0], text);
        } else {
            s->writer->End(reason, s->insns, out->x[0], nullptr);
        }
    } else {
        s->writer->End(reason, s->insns, out->x[0], nullptr);
    }
    // A finished call is complete on disk from here on: the tail (this End
    // record included) must not sit in a buffer the process may never get
    // to flush (a crash right after the call, as hooked code often does).
    s->writer->Flush();
    return out;
}
