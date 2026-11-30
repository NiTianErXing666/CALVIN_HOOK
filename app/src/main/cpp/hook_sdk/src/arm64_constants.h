#pragma once

#include <cstdint>
#include <cstddef>

// Minimal AArch64 instruction encoding/decoding helpers used by the inline hook engine.

namespace arm64 {

// --- Opcodes (unmasked base encodings) ---
constexpr uint32_t kNop     = 0xD503201F;
constexpr uint32_t kB       = 0x14000000;  // B imm26
constexpr uint32_t kBl      = 0x94000000;  // BL imm26
constexpr uint32_t kBCond   = 0x54000000;  // B.cond imm19
constexpr uint32_t kCBZ     = 0x34000000;  // CBZ  W/X, imm19   (bit 31 = sf)
constexpr uint32_t kCBNZ    = 0x35000000;  // CBNZ W/X, imm19   (bit 31 = sf)
constexpr uint32_t kTBZ     = 0x36000000;  // TBZ  W/X, #b5:b40, imm14
constexpr uint32_t kTBNZ    = 0x37000000;  // TBNZ W/X, #b5:b40, imm14
constexpr uint32_t kLdrLitW = 0x18000000;  // LDR  Wt, label
constexpr uint32_t kLdrLitX = 0x58000000;  // LDR  Xt, label
constexpr uint32_t kLdrswLit= 0x98000000;  // LDRSW Xt, label
constexpr uint32_t kAdr     = 0x10000000;
constexpr uint32_t kAdrp    = 0x90000000;
constexpr uint32_t kBr      = 0xD61F0000;  // BR Xn
constexpr uint32_t kBlr     = 0xD63F0000;  // BLR Xn

// CBZ/CBNZ and TBZ/TBNZ differ only in this bit
constexpr uint32_t kTestBranchInvert = 1u << 24;

// Register offsets in load/store encodings: LDR Xt, [Xn]
constexpr uint32_t kLdrWReg = 0xB9400000;  // LDR  Wt, [Xn]
constexpr uint32_t kLdrXReg = 0xF9400000;  // LDR  Xt, [Xn]
constexpr uint32_t kLdrswReg= 0xB9800000;  // LDRSW Xt, [Xn]
constexpr uint32_t kLdrSReg = 0xBD400000;  // LDR  St, [Xn]
constexpr uint32_t kLdrDReg = 0xFD400000;  // LDR  Dt, [Xn]
constexpr uint32_t kLdrQReg = 0x3DC00000;  // LDR  Qt, [Xn]

// MOV Xd, X17  (ORR Xd, XZR, X17)
constexpr uint32_t kMovFromX17Base = 0xAA0003E0 | (17u << 16);

// Register numbers
constexpr int kRegX16 = 16;
constexpr int kRegX17 = 17;  // IP1: intra-procedure scratch, dead at function entry
constexpr int kRegLR  = 30;

// Reach of PC-relative fields, in bytes. Offsets must satisfy -range <= off < range.
constexpr int64_t kBRange     = 1LL << 27;  // B / BL (imm26 << 2): +/-128MB
constexpr int64_t kBCondRange = 1LL << 21;  // B.cond / CB(N)Z / LDR literal / ADR (imm19 << 2): +/-1MB

// --- Bit helpers ---

inline uint32_t Bits(uint32_t val, int hi, int lo) {
    return (val >> lo) & ((1u << (hi - lo + 1)) - 1);
}

inline int64_t SignExtend(uint64_t val, int bits) {
    uint64_t mask = (1ull << bits) - 1;
    val &= mask;
    if (val & (1ull << (bits - 1))) val |= ~mask;
    return static_cast<int64_t>(val);
}

// --- PC-relative field decode (returns bytes) / encode (takes bytes) ---

inline int64_t DecodeImm26(uint32_t inst) {
    return SignExtend(inst & 0x03FFFFFF, 26) * 4;
}

inline uint32_t EncodeImm26(int64_t bytes) {
    return static_cast<uint32_t>((bytes / 4) & 0x03FFFFFF);
}

inline int64_t DecodeImm19(uint32_t inst) {
    return SignExtend(Bits(inst, 23, 5), 19) * 4;
}

// Returns the field already shifted into place (bits 23:5).
inline uint32_t EncodeImm19(int64_t bytes) {
    return static_cast<uint32_t>(((bytes / 4) & 0x7FFFF) << 5);
}

inline int64_t DecodeImm14(uint32_t inst) {
    return SignExtend(Bits(inst, 18, 5), 14) * 4;
}

inline uint32_t EncodeImm14(int64_t bytes) {
    return static_cast<uint32_t>(((bytes / 4) & 0x3FFF) << 5);
}

// ADR: 21-bit signed byte offset split into immlo (bits 30:29) and immhi (bits 23:5)
inline int64_t DecodeAdrImm(uint32_t inst) {
    uint32_t imm21 = (Bits(inst, 23, 5) << 2) | Bits(inst, 30, 29);
    return SignExtend(imm21, 21);
}

// ADRP: same split as ADR, but the value is in 4KB pages
inline int64_t DecodeAdrpImm(uint32_t inst) {
    uint32_t imm21 = (Bits(inst, 23, 5) << 2) | Bits(inst, 30, 29);
    return SignExtend(imm21, 21) * 4096;
}

inline bool InRange(int64_t offset, int64_t range) {
    return offset >= -range && offset < range && (offset % 4) == 0;
}

// --- Instruction classification ---

inline bool IsB(uint32_t inst)     { return (inst & 0xFC000000) == kB; }
inline bool IsBl(uint32_t inst)    { return (inst & 0xFC000000) == kBl; }
// bit 4 == 0 selects B.cond over the older test-bit-and-branch space that shares the top bits
inline bool IsBCond(uint32_t inst) { return (inst & 0xFF000010) == kBCond; }
inline bool IsCBNZ(uint32_t inst)  { return (inst & 0x7F000000) == kCBNZ; }
inline bool IsCBZ(uint32_t inst)   { return (inst & 0x7F000000) == kCBZ; }
inline bool IsTBNZ(uint32_t inst)  { return (inst & 0x7F000000) == kTBNZ; }
inline bool IsTBZ(uint32_t inst)   { return (inst & 0x7F000000) == kTBZ; }
inline bool IsADR(uint32_t inst)   { return (inst & 0x9F000000) == kAdr; }
inline bool IsADRP(uint32_t inst)  { return (inst & 0x9F000000) == kAdrp; }

// LDR (literal) for every operand type: opc(31:30) 011 V(26) 00 imm19 Rt.
// The mask leaves opc and V free, which covers W/X/LDRSW/PRFM and S/D/Q forms.
inline bool IsLdrLiteral(uint32_t inst) { return (inst & 0x3B000000) == 0x18000000; }

}  // namespace arm64
