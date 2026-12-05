#include "thunk.h"

#include <cstdint>
#include <cstring>

#include "memory_allocator.h"  // hook_sdk: executable memory pool

namespace qtrace {

namespace {

constexpr uint32_t kMovzX = 0xD2800000;
constexpr uint32_t kMovkX = 0xF2800000;
constexpr uint32_t kBrX = 0xD61F0000;
constexpr uint32_t kBtiJC = 0xD50324DF;  // accepts both calls and jumps

uint32_t MovzX(int rd, uint32_t imm16, uint32_t hw) {
    return kMovzX | ((hw & 3) << 21) | ((imm16 & 0xFFFF) << 5) | (rd & 31);
}

uint32_t MovkX(int rd, uint32_t imm16, uint32_t hw) {
    return kMovkX | ((hw & 3) << 21) | ((imm16 & 0xFFFF) << 5) | (rd & 31);
}

uint32_t BrX(int rn) { return kBrX | ((rn & 31) << 5); }

// movz/movk x<rd>, #value (4 instructions, all chunks emitted).
void EmitLoadImm(uint32_t* out, int rd, uint64_t value) {
    out[0] = MovzX(rd, static_cast<uint32_t>(value & 0xFFFF), 0);
    out[1] = MovkX(rd, static_cast<uint32_t>((value >> 16) & 0xFFFF), 1);
    out[2] = MovkX(rd, static_cast<uint32_t>((value >> 32) & 0xFFFF), 2);
    out[3] = MovkX(rd, static_cast<uint32_t>((value >> 48) & 0xFFFF), 3);
}

}  // namespace

void* BuildEntryThunk(const void* desc, const void* entry_common, uint64_t near, size_t* size) {
    // bti jc; sub sp,#80; save x9..x17; movz/movk x9,#desc;
    // movz/movk x10,#entry; br x10
    //
    // x9/x10 are needed to reach the common entry, so the caller's x9..x17
    // are parked in an 80-byte stack frame that qtrace_entry_common reads
    // back. Token-based protectors (VMPacker) pass state in x16 and break if
    // it is not restored. The bti matters: the hook gate reaches this block
    // with an indirect branch and the process may enforce BTI.
    constexpr size_t kCodeSize = 16 * sizeof(uint32_t);
    ExecMemoryAllocator& alloc = ExecMemoryAllocator::Shared();
    void* mem = nullptr;
    if (near != 0) {
        mem = alloc.Alloc(kCodeSize, static_cast<uintptr_t>(near), 0x3F000000);
    }
    if (mem == nullptr) mem = alloc.AllocAnywhere(kCodeSize);
    if (mem == nullptr) return nullptr;

    uint32_t code[16];
    code[0] = kBtiJC;
    code[1] = 0xD10143FF;  // sub sp, sp, #80
    code[2] = 0xA9002BE9;  // stp x9, x10, [sp]
    code[3] = 0xA90133EB;  // stp x11, x12, [sp, #16]
    code[4] = 0xA9023BED;  // stp x13, x14, [sp, #32]
    code[5] = 0xA90343EF;  // stp x15, x16, [sp, #48]
    code[6] = 0xF90023F1;  // str x17, [sp, #64]
    EmitLoadImm(code + 7, 9, reinterpret_cast<uint64_t>(desc));
    EmitLoadImm(code + 11, 10, reinterpret_cast<uint64_t>(entry_common));
    code[15] = BrX(10);

    if (!alloc.Write(mem, code, sizeof(code))) return nullptr;
    if (size != nullptr) *size = kCodeSize;
    return mem;
}

}  // namespace qtrace
