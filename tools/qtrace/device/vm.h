#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "common.h"
#include "config.h"

namespace QBDI {
class VM;
}

namespace qtrace {

struct Session;

// One QBDI VM per traced thread. The VM is created lazily on the first call
// that runs on that thread and lives until the thread exits (or the process).
class ThreadVM {
public:
    ThreadVM();
    ~ThreadVM();

    bool Init(const Config& cfg, const TargetDesc& desc, Session* session, std::string* err);
    bool active() const { return vm_ != nullptr; }

    // Injects the captured entry state, runs the original function from the
    // trampoline until it returns to the captured LR, and fills `out`.
    bool Run(const EntryCtx& in, EntryCtx* out);

    // Direct call (not via a hooked entry): run `start` with x0..x7 from
    // `gpr`, the remaining arguments on a synthetic stack, and a return
    // sentinel in x30. Used to replay a captured JNI call under QBDI without
    // patching the target module.
    bool RunDirect(uint64_t start, const uint64_t gpr[8], const uint64_t* stack_args,
                   int n_stack, uint64_t stop, uint64_t* ret_x0, uint64_t* ret_q0);

private:
    std::unique_ptr<QBDI::VM> vm_;
    Session* session_ = nullptr;
    TargetDesc desc_{};
};

}  // namespace qtrace
