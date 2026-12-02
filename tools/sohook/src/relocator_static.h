#pragma once

// Relocate instructions from their original address into a trampoline, using
// only PC-relative forms so the result needs no runtime load-bias fixup. The
// runtime engine's relocator emits absolute literals; this one never does.

#include <cstdint>
#include <string>
#include <vector>

namespace sohook {

struct StaticReloc {
    std::vector<uint8_t> code;
    // Offset in `code` of the first instruction emitted for each original
    // instruction, so branches inside the relocated range can be retargeted.
    std::vector<uint32_t> insn_offsets;
    bool valid = false;
    std::string error;
};

// `insns` are the original instructions at `src`; they are rebuilt as if they
// executed at `dst`, followed by a branch to `return_addr`. A branch whose
// target lies inside [src, src + count*4) is retargeted to its relocated copy.
StaticReloc RelocateStatic(const uint32_t *insns, uint32_t count, uint64_t src, uint64_t dst,
                           uint64_t return_addr);

}  // namespace sohook
