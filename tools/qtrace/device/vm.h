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

private:
    std::unique_ptr<QBDI::VM> vm_;
    Session* session_ = nullptr;
    TargetDesc desc_{};
};

}  // namespace qtrace
