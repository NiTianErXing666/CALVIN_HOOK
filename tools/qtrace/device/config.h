#pragma once

#include <cstdint>
#include <string>

namespace qtrace {

enum class RegsMode { None, Changes, All };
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
    RegsMode regs = RegsMode::Changes;
    MemMode mem = MemMode::ReadWrite;
    bool strings = true;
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
