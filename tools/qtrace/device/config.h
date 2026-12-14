#pragma once

#include <cstdint>
#include <string>

namespace qtrace {

enum class RegsMode { None, Changes, All };
enum class Granularity { Inst, Block };
enum class MemMode { None, Read, Write, ReadWrite };
enum class OutFormat { Jsonl, Text, Bin };

struct Config {
    // Target
    std::string module;     // soname or path fragment (target.module)
    std::string symbol;     // symbol name (target.symbol)
    uint64_t addr = 0;      // target.addr, used when symbol is empty
    bool have_addr = false;
    uint64_t offset = 0;    // target.offset, relative to target.module's base
    bool have_offset = false;
    std::string signature;  // Java signature, e.g. (JLjava/lang/String;)I

    // Trace
    std::string extra_modules;  // comma separated extra instrumented modules
    // Inst: one record per executed instruction (with its memory accesses).
    // Block: one record per basic block entered. No per-instruction
    // callbacks, so the code runs at JIT speed and a call worth hundreds of
    // millions of instructions still fits in time and bytes.
    Granularity granularity = Granularity::Inst;
    // Block granularity sampling. A block is recorded at most `repeat` times
    // per thread (0 = every time) unless its start is listed in `always`:
    // a run of hundreds of millions of instructions then costs the size of
    // its distinct blocks plus the blocks named in `always` (module-relative
    // offsets, comma separated), e.g. a VM's dispatcher and handler entries.
    uint64_t repeat = 0;
    std::string always;
    RegsMode regs = RegsMode::Changes;
    // Off by default: a memory callback runs for every access and dominates
    // the cost of an instruction trace. Turn on when the values are needed.
    MemMode mem = MemMode::None;
    // BL/RET argument probing (string / 4-byte ASCII). Costs a
    // process_vm_readv + scan per pointer-like argument, so off by default.
    bool strings = false;
    // Symbol names per instruction. Off by default: the record carries the
    // module and offset instead, which is what a symbol would say anyway.
    bool symbols = false;
    // Record only CALL/RET (and optionally MEM) rows, not every INSN. Full
    // instruction coverage at a fraction of the bytes; used by dgtrace for
    // whole-call data-flow runs.
    bool calls_only = false;
    // Record plain CALL/RET rows (default on). Turn off to keep only
    // syscall rows (trace.syscalls) over a whole execution.
    bool calls = true;
    // Emit a CALL-shaped row for every SVC instruction: a0 = syscall number,
    // a1..a7 = arguments, with string probing.
    bool syscalls = false;
    // Disassembly text per instruction. On by default (cached per pc); set
    // off for the smallest/fastest record (pc + changed registers only).
    bool asm_text = true;
    bool fp = false;
    uint64_t max_insns = 500000;
    uint64_t max_mem = 200000;
    std::string out = "/data/local/tmp/qtrace-%p-%t.bin";
    OutFormat format = OutFormat::Bin;
    // Optional global budget for all trace files of this process. 0 means
    // unlimited (default): tracing continues until the process ends or the
    // user stops it. Set it (1 MiB .. 5 GiB) to cap the total size.
    uint64_t max_bytes = 0;
    // Flush the per-thread L1 buffer when it has data this old (0 = only when
    // full / at exit). Keeps a live trace at most flush_ms stale.
    uint32_t flush_ms = 1000;
    // Instrument only [target, target+scope_bytes) instead of the whole module.
    // Used to trace a single small dispatcher without slowing the caller down.
    bool scope_function = false;
    uint64_t scope_bytes = 0x400;
    bool block_signals = false;
    bool verbose = false;
    int max_threads = 8;
};

// Parses a `key = value` file. Missing file or unknown keys are errors only
// when the corresponding value is required by the caller.
bool LoadConfig(const char* path, Config* cfg, std::string* err);

// Same parser, from an in-memory text. Used when an app process cannot read
// the config file (e.g. it lives in /data/local/tmp).
bool LoadConfigText(const char* text, Config* cfg, std::string* err);

// Expands %p (pid) and %t (tid) in `pattern`.
std::string ExpandPath(const std::string& pattern, int pid, int tid);

}  // namespace qtrace
