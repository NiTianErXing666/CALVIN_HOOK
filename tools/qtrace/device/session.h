#pragma once

// Per-thread tracing session, shared by the dispatcher, the QBDI wrapper and
// the callbacks. Internal header: not part of the stable interface.

#include <memory>
#include <unordered_map>
#include <unordered_set>

#include <QBDI/State.h>

#include "common.h"
#include "config.h"
#include "jni_decode.h"
#include "symbols.h"
#include "vm.h"
#include "writer.h"

namespace qtrace {

// Per-pc instruction facts. Symbol and disassembly text are interned once per
// pc and referenced by id afterwards; the record path then does a single
// array probe instead of a disassembly + symbol lookup + two string hashes.
struct InsnMemo {
    uint64_t pc;
    uint32_t sym_id;
    uint32_t asm_id;
    uint8_t flags;  // trace::kInsnCall / kInsnRet
    uint8_t valid;
    uint8_t pad[6];
};
constexpr size_t kInsnMemoBits = 14;  // 16 K entries (384 KiB per thread)
constexpr size_t kInsnMemoSize = size_t{1} << kInsnMemoBits;

struct Session {
    const Config* cfg = nullptr;
    const TargetDesc* desc = nullptr;
    Symbolizer* sym = nullptr;
    const std::unordered_set<uint64_t>* always_abs = nullptr;  // block starts never sampled out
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

    // Direct-mapped pc -> (sym_id, asm_id, flags). Lazily allocated the first
    // time an instruction record is written.
    std::unique_ptr<InsnMemo[]> insn_memo;

    // Register state at the previous basic block entry (block granularity).
    QBDI::GPRState block_prev{};
    bool have_block_prev = false;
    std::unordered_map<uint64_t, uint32_t> block_seen;  // block start -> entries, for trace.repeat

    // Block granularity: true while the block being executed got a BLOCK
    // record (was not sampled out). MemAccessCb drops accesses otherwise, so
    // trace.mem only pays for blocks that are actually in the trace.
    bool block_recording = false;

    int depth = 0;
    bool stopped = false;
    bool failed = false;
    char stop_reason[32] = {0};

    uint64_t cur = 0;    // current instruction number (1-based)
    uint64_t insns = 0;  // executed instructions (block granularity: estimated)
    uint64_t blocks = 0; // basic blocks entered (block granularity)
    uint64_t mems = 0;
    uint64_t calls = 0;  // traced calls so far

    JniDecoder jni;
    bool jni_valid = false;

    void Stop(const char* why);
};

}  // namespace qtrace
