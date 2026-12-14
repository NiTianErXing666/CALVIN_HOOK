#include "vm.h"

#include <android/log.h>

#include <pthread.h>
#include <signal.h>

#include <cstring>

#include <sys/mman.h>

#include <QBDI/VM.h>

#include "callbacks.h"
#include "session.h"
#include "target.h"

namespace qtrace {

namespace {

void SplitModules(const std::string& list, std::vector<std::string>* out) {
    size_t start = 0;
    while (start < list.size()) {
        size_t comma = list.find(',', start);
        if (comma == std::string::npos) comma = list.size();
        std::string item = list.substr(start, comma - start);
        const size_t first = item.find_first_not_of(" \t");
        const size_t last = item.find_last_not_of(" \t");
        if (first != std::string::npos) out->push_back(item.substr(first, last - first + 1));
        start = comma + 1;
    }
}

// Set of asynchronous signals to block while the VM runs, when configured.
void BuildSignalSet(sigset_t* set) {
    sigemptyset(set);
    sigaddset(set, SIGUSR1);
    sigaddset(set, SIGUSR2);
    sigaddset(set, SIGALRM);
    sigaddset(set, SIGPROF);
    sigaddset(set, SIGVTALRM);
    sigaddset(set, SIGIO);
    sigaddset(set, SIGPIPE);
}

}  // namespace

ThreadVM::ThreadVM() = default;
ThreadVM::~ThreadVM() = default;

bool ThreadVM::Init(const Config& cfg, const TargetDesc& desc, Session* session, std::string* err) {
    session_ = session;
    desc_ = desc;

    vm_ = std::make_unique<QBDI::VM>(std::string(), std::vector<std::string>(),
                                     QBDI::OPT_ENABLE_BTI | QBDI::OPT_DISABLE_OPTIONAL_FPR);
    if (vm_ == nullptr) {
        *err = "cannot create a QBDI VM";
        return false;
    }

    if (cfg.granularity == Granularity::Block) {
        vm_->addVMEventCB(QBDI::BASIC_BLOCK_ENTRY, BlockEntryCb, session);
        // Memory accesses in block mode are tagged with the instruction that
        // made them and only kept for blocks that got a BLOCK record.
        if (cfg.mem != MemMode::None) {
            vm_->addMemAccessCB(QBDI::MEMORY_READ_WRITE, MemAccessCb, session);
        }
    } else {
        vm_->addCodeCB(QBDI::PREINST, PreInstCb, session);
        vm_->addCodeCB(QBDI::POSTINST, PostInstCb, session);
        if (cfg.mem != MemMode::None) {
            vm_->addMemAccessCB(QBDI::MEMORY_READ_WRITE, MemAccessCb, session);
        }
    }

    if (cfg.scope_function) {
        // Trace only the target function's code (e.g. a tiny call dispatcher),
        // leaving the rest of the module to run natively.
        vm_->addInstrumentedRange(desc.target,
                                  desc.target + cfg.scope_bytes);
        __android_log_print(ANDROID_LOG_INFO, "qtrace",
                            "scope=function %p..%p",
                            reinterpret_cast<void*>(desc.target),
                            reinterpret_cast<void*>(desc.target + cfg.scope_bytes));
    } else if (!vm_->addInstrumentedModuleFromAddr(desc.target)) {
        *err = "cannot instrument the module containing the target";
        return false;
    }
    // The trampoline lives outside any module: instrument it explicitly so the
    // displaced instructions and the branch back are traced too.
    if (desc.tramp == 0) {
        *err = "trampoline is not published yet";
        return false;
    }
    vm_->addInstrumentedRange(desc.tramp, desc.tramp + kTrampolineBytes);

    std::vector<std::string> extra;
    SplitModules(cfg.extra_modules, &extra);
    for (const std::string& name : extra) {
        if (!vm_->addInstrumentedModule(name)) {
            if (cfg.verbose) {
                // Not fatal: the module may simply not be loaded.
            }
        }
    }
    return true;
}

bool ThreadVM::Run(const EntryCtx& in, EntryCtx* out) {
    if (vm_ == nullptr) return false;

    QBDI::GPRState* st = vm_->getGPRState();
    QBDI::FPRState* fs = vm_->getFPRState();
    if (st == nullptr || fs == nullptr) return false;

    // Inject the state captured at the hooked entry, callee-saved registers
    // included: the traced function's own save/restore then keeps the
    // caller's live values, and the stub hands those back on return.
    // Caller-saved x9..x17 are captured because some ABIs use them for
    // hidden arguments.
    std::memset(st, 0, sizeof(*st));
    for (int i = 0; i < 9; i++) QBDI_GPR_SET(st, i, in.x[i]);
    // x9..x17 are caller-saved, but non-standard ABIs (VMPacker passes a
    // token in x16) read them at entry. The thunk captured them explicitly.
    for (int i = 0; i < 9; i++) QBDI_GPR_SET(st, 9 + i, in.x9_17[i]);
    QBDI_GPR_SET(st, 18, in.x18);
    for (int i = 0; i < 10; i++) QBDI_GPR_SET(st, 19 + i, in.x19_28[i]);
    QBDI_GPR_SET(st, 29, in.x29);
    QBDI_GPR_SET(st, 30, in.x30);
    QBDI_GPR_SET(st, 31, in.sp);
    st->pc = desc_.tramp;
    for (int i = 0; i < 8; i++) {
        const __uint128_t v = (static_cast<__uint128_t>(in.q[i][1]) << 64) | in.q[i][0];
        switch (i) {
            case 0: fs->v0 = v; break;
            case 1: fs->v1 = v; break;
            case 2: fs->v2 = v; break;
            case 3: fs->v3 = v; break;
            case 4: fs->v4 = v; break;
            case 5: fs->v5 = v; break;
            case 6: fs->v6 = v; break;
            default: fs->v7 = v; break;
        }
    }
    fs->fpcr = in.fpcr;
    fs->fpsr = in.fpsr;

    // Stop when the function returns to the caller's real continuation. A null
    // LR means the call cannot be modelled: let the caller run it natively.
    if (in.x30 == 0) return false;
    const uint64_t stop = in.x30;

    const bool block = session_ != nullptr && session_->cfg != nullptr && session_->cfg->block_signals;
    sigset_t set{}, old{};
    if (block) {
        BuildSignalSet(&set);
        pthread_sigmask(SIG_BLOCK, &set, &old);
    }
    const bool ran = vm_->run(desc_.tramp, stop);
    // The guest's epilogue has already restored the caller's sp when it
    // returns; only a run stopped inside the function still needs the
    // entry sp, or the caller would resume with its frame shifted.
    const uint64_t final_sp = QBDI_GPR_GET(st, 31);
    __android_log_print(ANDROID_LOG_INFO, "qtrace",
                        "run tramp=%p stop=%p ran=%d target=%p",
                        reinterpret_cast<void*>(desc_.tramp),
                        reinterpret_cast<void*>(stop), ran ? 1 : 0,
                        reinterpret_cast<void*>(desc_.target));
    if (block) pthread_sigmask(SIG_SETMASK, &old, nullptr);
    if (!ran) return false;
    if (session_ == nullptr || !session_->stopped) out->sp = final_sp;

    out->x[0] = QBDI_GPR_GET(st, 0);
    out->x[1] = QBDI_GPR_GET(st, 1);  // 128-bit integer returns
    for (int i = 0; i < 9; i++) out->x9_17[i] = QBDI_GPR_GET(st, 9 + i);
    const __uint128_t fpr[4] = {fs->v0, fs->v1, fs->v2, fs->v3};
    for (int i = 0; i < 4; i++) {
        out->q[i][0] = static_cast<uint64_t>(fpr[i]);
        out->q[i][1] = static_cast<uint64_t>(fpr[i] >> 64);
    }
    out->action = kActionTraced;
    return true;
}

bool ThreadVM::RunDirect(uint64_t start, const uint64_t gpr[8], const uint64_t* stack_args,
                         int n_stack, uint64_t stop, uint64_t* ret_x0, uint64_t* ret_q0) {
    if (vm_ == nullptr || start == 0 || stop == 0 || gpr == nullptr) return false;
    if (n_stack < 0 || n_stack > 64 || (n_stack > 0 && stack_args == nullptr)) return false;
    QBDI::GPRState* st = vm_->getGPRState();
    QBDI::FPRState* fs = vm_->getFPRState();
    if (st == nullptr || fs == nullptr) return false;

    constexpr size_t kStack = 256 * 1024;
    void* region = mmap(nullptr, kStack, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (region == MAP_FAILED) return false;
    // Arguments beyond x7 live at [sp], [sp+8], ... and the caller's stack
    // grows down from sp, so reserve the argument area below the top.
    const uint64_t top = reinterpret_cast<uint64_t>(region) + kStack;
    const uint64_t arg_bytes = 8u * static_cast<uint64_t>(n_stack);
    if (arg_bytes + 4096 > kStack) {
        munmap(region, kStack);
        return false;
    }
    const uint64_t sp = (top - arg_bytes) & ~static_cast<uint64_t>(15);
    for (int i = 0; i < n_stack; ++i) {
        *reinterpret_cast<uint64_t*>(sp + 8u * static_cast<unsigned>(i)) = stack_args[i];
    }

    std::memset(st, 0, sizeof(*st));
    for (int i = 0; i < 8; ++i) QBDI_GPR_SET(st, i, gpr[i]);
    // x18 is the shadow-call-stack pointer on some Android builds; keep the
    // caller's live value instead of zeroing it.
    uint64_t x18 = 0;
    __asm__ volatile("mov %0, x18" : "=r"(x18));
    QBDI_GPR_SET(st, 18, x18);
    QBDI_GPR_SET(st, 30, stop);
    QBDI_GPR_SET(st, 31, sp);
    st->pc = start;

    const bool ran = vm_->run(start, stop);
    if (ret_x0) *ret_x0 = QBDI_GPR_GET(st, 0);
    if (ret_q0) {
        const __uint128_t v = fs->v0;
        *ret_q0 = static_cast<uint64_t>(v);
    }
    munmap(region, kStack);
    return ran;
}

}  // namespace qtrace
