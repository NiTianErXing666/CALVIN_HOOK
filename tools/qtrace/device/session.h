#pragma once

// Per-thread tracing session, shared by the dispatcher, the QBDI wrapper and
// the callbacks. Internal header: not part of the stable interface.

#include <memory>

#include <QBDI/State.h>

#include "common.h"
#include "config.h"
#include "jni_decode.h"
#include "symbols.h"
#include "vm.h"
#include "writer.h"

namespace qtrace {

struct Session {
    const Config* cfg = nullptr;
    const TargetDesc* desc = nullptr;
    Symbolizer* sym = nullptr;
    std::unique_ptr<Writer> writer;
    std::unique_ptr<ThreadVM> vm;

    // Result context handed back to entry.S. `nested` is used by reentrant
    // entries so they cannot overwrite the context the suspended outer entry
    // will consume.
    EntryCtx out;
    EntryCtx nested;

    // State before the current instruction (snapshot in PREINST).
    QBDI::GPRState pre{};
    bool have_pre = false;

    int depth = 0;
    bool stopped = false;
    bool failed = false;
    char stop_reason[32] = {0};

    uint64_t cur = 0;    // current instruction number (1-based)
    uint64_t insns = 0;
    uint64_t mems = 0;
    uint64_t calls = 0;  // traced calls so far

    JniDecoder jni;
    bool jni_valid = false;

    void Stop(const char* why);
};

}  // namespace qtrace
