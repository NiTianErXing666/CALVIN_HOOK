#pragma once

// Device-side tracer core. The entry thunk (see thunk.h / entry.S) captures the
// original register state and calls qtrace_dispatch(); everything else lives
// behind these two C entry points.

#include <cstdint>
#include <string>
#include <unordered_set>

#include "common.h"
#include "config.h"
#include "symbols.h"
#include "target.h"

namespace qtrace {

// Global state shared by all threads (target descriptor, symbolizer, config).
struct GlobalState {
    Config config;
    Target target;
    TargetDesc desc;
    Symbolizer symbols;
    bool ready = false;
    std::unordered_set<uint64_t> always_abs;  // block starts recorded on every entry
};

GlobalState* Globals();

// Installs the hook and prepares the tracer. Must be called once, after the
// configurations has been loaded and the target resolved.
bool StartTracer(const Config& cfg, const Target& target, std::string* err);
void StopTracer();

}  // namespace qtrace

// Called from entry.S (never directly from C++). Returns the per-thread output
// context the stub must consume.
extern "C" qtrace::EntryCtx* qtrace_dispatch(qtrace::TargetDesc* desc,
                                             const qtrace::EntryCtx* in);

// Flushes the calling thread's trace writer (the background thread writes
// batches anyway; this makes the tail visible immediately).
extern "C" void qtrace_flush();

// Returns a per-thread dispatch stack top (16-byte aligned), allocating it on
// first use. Called from entry.S before switching stacks.
extern "C" void* qtrace_thread_stack();
