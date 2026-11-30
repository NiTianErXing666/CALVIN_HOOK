#pragma once

#include <cstdint>
#include <vector>

namespace arm64 {

struct RelocatedCode {
    std::vector<uint8_t> code;  // ready to be copied to `dst`
    bool valid = false;         // false when an instruction cannot be relocated
};

// Relocate `count` instructions from `src` so they behave identically when
// executed at `dst`, then append a branch to `return_addr` and the literals the
// relocated code needs.
//
// Every branch the relocated code takes is a direct B whenever the target is in
// reach, so nothing clobbers a register and nothing lands on a BTI-guarded page
// through an indirect branch. Only X17 is used as scratch, which is dead at
// function entry (where relocated code runs).
RelocatedCode RelocateInstructions(uintptr_t src, uint32_t count, uintptr_t dst,
                                   uint64_t return_addr);

// LDR X17, =target ; BR X17 ; .quad target — an absolute jump for memory the
// engine owns (never written over hooked code).
std::vector<uint8_t> BuildAbsoluteJump(uint64_t target);

}  // namespace arm64
