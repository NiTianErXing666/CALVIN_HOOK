#pragma once

// AArch64 encoders used by the offline patcher. Every branch/address here is a
// link-time vaddr delta; the runtime load bias cancels on both sides, so the
// emitted code stays correct under ASLR without any runtime fixup.

#include <cstdint>

namespace sohook::a64 {

constexpr uint32_t kNop    = 0xD503201F;
constexpr uint32_t kBtiC   = 0xD503245F;  // BTI c: landing pad, NOP on older CPUs
constexpr uint32_t kBr     = 0xD61F0000;
constexpr uint32_t kBlr    = 0xD63F0000;
constexpr uint32_t kRet    = 0xD65F0000;
constexpr uint32_t kB      = 0x14000000;
constexpr uint32_t kBl     = 0x94000000;
constexpr uint32_t kBCond  = 0x54000000;
constexpr uint32_t kCbz    = 0x34000000;
constexpr uint32_t kCbnz   = 0x35000000;
constexpr uint32_t kTbz    = 0x36000000;
constexpr uint32_t kTbnz   = 0x37000000;
constexpr uint32_t kAdr    = 0x10000000;
constexpr uint32_t kAdrp   = 0x90000000;
constexpr uint32_t kAddImm = 0x91000000;  // ADD Xd, Xn, #imm12
constexpr uint32_t kLdrX   = 0xF9400000;  // LDR Xt, [Xn, #imm12*8]
constexpr uint32_t kMovzX  = 0xD2800000;
constexpr uint32_t kMovkX  = 0xF2800000;

constexpr uint64_t kPage = 0x1000;

inline int64_t PageDelta(uint64_t target, uint64_t from_pc) {
    return static_cast<int64_t>((target & ~(kPage - 1)) - (from_pc & ~(kPage - 1))) / 4096;
}

inline bool CanB(int64_t off) {
    return off >= -(int64_t(1) << 27) && off < (int64_t(1) << 27) && (off % 4) == 0;
}

inline bool CanAdr(int64_t off) {
    return off >= -(int64_t(1) << 20) && off < (int64_t(1) << 20);
}

inline bool CanAdrpPages(int64_t pages) {
    return pages >= -(int64_t(1) << 20) && pages < (int64_t(1) << 20);
}

inline uint32_t B(int64_t off) {
    return static_cast<uint32_t>(kB | (((off / 4) & 0x03FFFFFF)));
}

inline uint32_t BCond(uint32_t cond, int64_t off) {
    return static_cast<uint32_t>(kBCond | (((off / 4) & 0x7FFFF) << 5) | (cond & 0xF));
}

inline uint32_t Cbz(uint32_t rt, int64_t off) {
    return static_cast<uint32_t>(kCbz | (((off / 4) & 0x7FFFF) << 5) | (rt & 0x1F));
}

inline uint32_t Cbnz(uint32_t rt, int64_t off) {
    return static_cast<uint32_t>(kCbnz | (((off / 4) & 0x7FFFF) << 5) | (rt & 0x1F));
}

inline uint32_t Tbz(uint32_t rt, uint32_t bit, int64_t off) {
    uint32_t b5 = (bit >> 5) & 1, b40 = bit & 0x1F;
    return static_cast<uint32_t>(kTbz | (b5 << 31) | (((off / 4) & 0x3FFF) << 5) | (b40 << 19) |
                                 (rt & 0x1F));
}

inline uint32_t Tbnz(uint32_t rt, uint32_t bit, int64_t off) {
    uint32_t b5 = (bit >> 5) & 1, b40 = bit & 0x1F;
    return static_cast<uint32_t>(kTbnz | (b5 << 31) | (((off / 4) & 0x3FFF) << 5) | (b40 << 19) |
                                 (rt & 0x1F));
}

inline uint32_t Adr(int rd, int64_t off) {
    uint64_t v = static_cast<uint64_t>(off);
    return static_cast<uint32_t>(kAdr | ((v & 3) << 29) | (((v >> 2) & 0x7FFFF) << 5) | (rd & 0x1F));
}

inline uint32_t Adrp(int rd, int64_t pages) {
    uint64_t v = static_cast<uint64_t>(pages);
    return static_cast<uint32_t>(kAdrp | ((v & 3) << 29) | (((v >> 2) & 0x7FFFF) << 5) | (rd & 0x1F));
}

inline uint32_t AddImm(int rd, int rn, uint32_t imm12) {
    return static_cast<uint32_t>(kAddImm | ((imm12 & 0xFFF) << 10) | ((rn & 0x1F) << 5) | (rd & 0x1F));
}

inline uint32_t AddReg(int rd, int rn, int rm) {
    return 0x8B000000u | ((rm & 0x1F) << 16) | ((rn & 0x1F) << 5) | (rd & 0x1F);
}

inline uint32_t LdrX(int rt, int rn, uint32_t imm) {
    return static_cast<uint32_t>(kLdrX | (((imm / 8) & 0xFFF) << 10) | ((rn & 0x1F) << 5) |
                                 (rt & 0x1F));
}

inline uint32_t Br(int rn) { return kBr | ((rn & 0x1F) << 5); }
inline uint32_t Blr(int rn) { return kBlr | ((rn & 0x1F) << 5); }
inline uint32_t Ret(int rn = 30) { return kRet | ((rn & 0x1F) << 5); }

inline bool IsBr(uint32_t inst) { return (inst & 0xFFFFFC1F) == kBr; }
inline bool IsBlr(uint32_t inst) { return (inst & 0xFFFFFC1F) == kBlr; }
inline bool IsRet(uint32_t inst) { return (inst & 0xFFFFFC1F) == kRet; }

inline uint32_t MovzX(int rd, uint32_t imm16, uint32_t hw) {
    return static_cast<uint32_t>(kMovzX | ((hw & 3) << 21) | ((imm16 & 0xFFFF) << 5) | (rd & 0x1F));
}

inline uint32_t MovkX(int rd, uint32_t imm16, uint32_t hw) {
    return static_cast<uint32_t>(kMovkX | ((hw & 3) << 21) | ((imm16 & 0xFFFF) << 5) | (rd & 0x1F));
}

// ADR/ADRP/ADD sequence that materializes `target` into `rd`, wherever it is.
inline void EmitMaterialize(uint32_t *out, int rd, uint64_t target, uint64_t pc) {
    out[0] = Adrp(rd, PageDelta(target, pc));
    out[1] = AddImm(rd, rd, static_cast<uint32_t>(target & 0xFFF));
}

}  // namespace sohook::a64
