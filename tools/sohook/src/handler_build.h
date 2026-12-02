#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sohook {

struct HandlerDefsym {
    std::string name;
    uint64_t value;
};

// Resolves a `sohook_orig_<name>` reference for a hook that is not installed
// in this run. The patcher answers with <name>'s own entry: unpatched, it
// still is the original code. Return false to fail the build.
using OrigResolver = std::function<bool(const std::string &name, uint64_t *vaddr)>;

struct HandlerBlob {
    std::vector<uint8_t> text;
    std::vector<uint8_t> rodata;
    std::vector<uint8_t> data;
    size_t bss_size = 0;
    std::vector<uint64_t> handler_offsets;  // per requested symbol, from text_base

    // Where lld actually put each output section, relative to the requested
    // bases. lld may insert padding before a section (alignment), so these are
    // not necessarily 0; the patcher must place the section bytes at exactly
    // these offsets or every absolute (ADRP/ADD) reference in the blob is off.
    uint64_t text_offset = 0;     // .text  - text_base
    uint64_t rodata_offset = 0;   // .rodata - text_base
    uint64_t data_offset = 0;     // .data  - data_base (0 if no .data)
    uint64_t bss_offset = 0;      // .bss   - bss_base
};

bool FindNdk(std::string *ndk, std::string *err);

// Compile `source` + runtime/sohook_rt.c, link them as a self-contained blob
// at `text_base`/`data_base`/`bss_base`, and return the section bytes plus the
// offsets of `handler_symbols` (in order). Call twice: first with placeholder
// addresses to learn sizes/offsets, then with the final ones. `defsyms` give
// the trampolines of the hooks installed in this run; any other
// sohook_orig_<name> the source references goes through `resolve_orig`.
bool BuildHandler(const std::string &source, const std::vector<std::string> &handler_symbols,
                  const std::vector<std::string> &includes,
                  const std::vector<std::string> &cflags, const std::string &ndk,
                  const std::string &workdir, uint64_t text_base, uint64_t data_base,
                  uint64_t bss_base, const std::vector<HandlerDefsym> &defsyms,
                  const OrigResolver &resolve_orig,
                  HandlerBlob *out, std::string *err);

}  // namespace sohook
