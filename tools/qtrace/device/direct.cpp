// Direct QBDI invocation of a captured JNI native call.
//
// Why this exists: dgtrace intercepts initNative/ssNative at the ART boundary
// (ArtMethod data swap), so the module's code is never patched. To trace the
// call itself we ask QBDI to execute the captured native entry with the
// captured arguments, on a synthetic stack, and stop at a return sentinel.
//
// Exported as:
//   int qtrace_run_call(void* fn, const uint64_t gpr[8], const uint64_t* stack,
//                       int n_stack, int ret_kind, const char* cfg_text,
//                       const char* out_override, uint64_t* ret_x0, uint64_t* ret_q0);

#include <android/log.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_set>

#include "common.h"
#include "config.h"
#include "session.h"
#include "symbols.h"
#include "target.h"
#include "vm.h"

namespace qtrace {
namespace {

uint64_t StopPage() {
    // Callable from concurrent replay/ss threads: publish the page atomically
    // and let a loser unmap its duplicate.
    static std::atomic<uint64_t> page{0};
    const uint64_t existing = page.load(std::memory_order_acquire);
    if (existing != 0) return existing;
    void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return 0;
    const uint32_t ret = 0xd65f03c0;  // ret
    std::memcpy(p, &ret, sizeof(ret));
    if (mprotect(p, 4096, PROT_READ | PROT_EXEC) != 0) {
        munmap(p, 4096);
        return 0;
    }
    const uint64_t addr = reinterpret_cast<uint64_t>(p);
    uint64_t expected = 0;
    if (!page.compare_exchange_strong(expected, addr, std::memory_order_acq_rel)) {
        munmap(p, 4096);
        return expected;
    }
    return addr;
}

}  // namespace
}  // namespace qtrace

extern "C" __attribute__((visibility("default"))) int qtrace_run_call(
    void* fn, const uint64_t gpr[8], const uint64_t* stack_args, int n_stack,
    int ret_kind, const char* cfg_text, const char* out_override,
    uint64_t* ret_x0, uint64_t* ret_q0) {
    using namespace qtrace;

    Config cfg;
    std::string err;
    if (cfg_text != nullptr && *cfg_text != '\0') {
        if (!LoadConfigText(cfg_text, &cfg, &err)) {
            __android_log_print(ANDROID_LOG_ERROR, "qtrace", "run_call cfg: %s", err.c_str());
            return -1;
        }
    }
    if (out_override != nullptr && *out_override != '\0') cfg.out = out_override;

    Dl_info info{};
    uint64_t base = 0;
    std::string module = "?";
    if (dladdr(fn, &info) != 0) {
        base = reinterpret_cast<uint64_t>(info.dli_fbase);
        if (info.dli_fname != nullptr) {
            const char* slash = std::strrchr(info.dli_fname, '/');
            module = slash ? slash + 1 : info.dli_fname;
        }
    }

    TargetDesc desc{};
    desc.target = reinterpret_cast<uint64_t>(fn);
    desc.tramp = desc.target;  // direct call: start at the function itself
    desc.module_base = base;
    desc.target_off = base != 0 ? desc.target - base : 0;
    desc.patch_insns = 0;
    desc.ret_kind = static_cast<uint32_t>(ret_kind);
    std::snprintf(desc.module, sizeof(desc.module), "%s", module.c_str());
    std::snprintf(desc.symbol, sizeof(desc.symbol), "%s", "direct");

    auto session = std::make_unique<Session>();
    session->cfg = &cfg;
    static std::unordered_set<uint64_t> no_always;
    session->always_abs = &no_always;
    session->desc = &desc;

    Symbolizer sym;
    sym.Refresh();
    session->sym = &sym;

    session->writer = std::make_unique<Writer>();
    // Per-writer budget: a background init replay and a synchronous ss trace
    // can run at the same time and must not share one counter.
    session->writer->SetLocalBudget(cfg.max_bytes);
    if (!session->writer->Open(cfg, getpid(), static_cast<int>(gettid()), &err)) {
        __android_log_print(ANDROID_LOG_ERROR, "qtrace", "writer: %s", err.c_str());
        return -2;
    }
    session->vm = std::make_unique<ThreadVM>();
    if (!session->vm->Init(cfg, desc, session.get(), &err)) {
        __android_log_print(ANDROID_LOG_ERROR, "qtrace", "vm init: %s", err.c_str());
        return -3;
    }
    session->writer->Meta(desc.module, desc.symbol, desc.signature,
                          cfg.extra_modules.c_str(), desc.module_base, desc.tramp,
                          static_cast<uint32_t>(desc.target_off), desc.patch_insns);

    const uint64_t stop = StopPage();
    if (stop == 0) return -4;
    const bool ran = session->vm->RunDirect(desc.target, gpr, stack_args, n_stack, stop,
                                            ret_x0, ret_q0);
    session->writer->End(ran ? "return" : "run-failed", session->insns,
                         ret_x0 ? *ret_x0 : 0, nullptr);
    session->writer->Flush();
    return ran ? 0 : -5;
}
