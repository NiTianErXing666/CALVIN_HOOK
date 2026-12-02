#include "relocator_static.h"

#include <cstring>

#include "arm64_constants.h"
#include "arm64_emit.h"

namespace sohook {

namespace {

using arm64::Bits;
using arm64::DecodeAdrImm;
using arm64::DecodeAdrpImm;
using arm64::DecodeImm14;
using arm64::DecodeImm19;
using arm64::DecodeImm26;
using arm64::IsADR;
using arm64::IsADRP;
using arm64::IsB;
using arm64::IsBCond;
using arm64::IsBl;
using arm64::IsCBNZ;
using arm64::IsCBZ;
using arm64::IsLdrLiteral;
using arm64::IsTBNZ;
using arm64::IsTBZ;
using arm64::kLdrDReg;
using arm64::kLdrQReg;
using arm64::kLdrSReg;
using arm64::kLdrswReg;
using arm64::kLdrWReg;
using arm64::kLdrXReg;

// Register form of a literal load, with the base register set to X17.
// Returns false for unallocated encodings; `out` is 0 for PRFM (a hint).
bool DecodeLdrLiteralRegisterForm(uint32_t inst, uint32_t &out) {
    uint32_t opc = inst >> 30;
    uint32_t v = (inst >> 26) & 1;
    uint32_t rt = inst & 31;
    uint32_t base;
    if (!v) {
        switch (opc) {
            case 0: base = kLdrWReg; break;
            case 1: base = kLdrXReg; break;
            case 2: base = kLdrswReg; break;
            default: return true;  // PRFM (literal)
        }
    } else {
        switch (opc) {
            case 0: base = kLdrSReg; break;
            case 1: base = kLdrDReg; break;
            case 2: base = kLdrQReg; break;
            default: return false;
        }
    }
    out = base | (17u << 5) | rt;
    return true;
}

bool IsInternal(uint64_t target, uint64_t src, uint64_t src_end) {
    return target >= src && target < src_end;
}

int64_t TargetOf(uint32_t inst, uint64_t pc) {
    if (IsB(inst) || IsBl(inst)) return static_cast<int64_t>(pc) + DecodeImm26(inst);
    if (IsBCond(inst) || IsCBZ(inst) || IsCBNZ(inst))
        return static_cast<int64_t>(pc) + DecodeImm19(inst);
    return static_cast<int64_t>(pc) + DecodeImm14(inst);  // TBZ/TBNZ
}

bool IsConditionalBranch(uint32_t inst) {
    return IsBCond(inst) || IsCBZ(inst) || IsCBNZ(inst) || IsTBZ(inst) || IsTBNZ(inst);
}

bool IsDirectBranch(uint32_t inst) { return IsB(inst) || IsBl(inst); }

}  // namespace

StaticReloc RelocateStatic(const uint32_t *insns, uint32_t count, uint64_t src, uint64_t dst,
                           uint64_t return_addr) {
    StaticReloc r;
    if (count == 0 || (src & 3) || (dst & 3) || (return_addr & 3)) {
        r.error = "unaligned or empty relocation request";
        return r;
    }
    const uint64_t src_end = src + static_cast<uint64_t>(count) * 4;

    // Pass 1: how many words each instruction becomes, and where each starts.
    r.insn_offsets.reserve(count);
    uint64_t cursor = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t inst = insns[i];
        const uint64_t pc = src + static_cast<uint64_t>(i) * 4;
        const uint64_t tpc = dst + cursor;
        uint32_t words = 1;

        if (IsDirectBranch(inst)) {
            const int64_t t = TargetOf(inst, pc);
            if (!IsInternal(static_cast<uint64_t>(t), src, src_end) &&
                !a64::CanB(t - static_cast<int64_t>(tpc))) {
                if (!a64::CanAdrpPages(a64::PageDelta(static_cast<uint64_t>(t), tpc))) {
                    r.error = "branch target outside ADRP reach";
                    return r;
                }
                words = 3;
            }
        } else if (IsConditionalBranch(inst)) {
            const int64_t t = TargetOf(inst, pc);
            const bool internal = IsInternal(static_cast<uint64_t>(t), src, src_end);
            const bool always = IsBCond(inst) && (inst & 0xF) >= 14u;
            if (always) {
                // AL/NV behave like an unconditional branch.
                words = (internal || a64::CanB(t - static_cast<int64_t>(tpc))) ? 1 : 3;
            } else if (internal || a64::CanB(t - static_cast<int64_t>(tpc + 4))) {
                words = 2;
            } else {
                words = 4;
            }
        } else if (IsADR(inst)) {
            const int64_t t = static_cast<int64_t>(pc) + DecodeAdrImm(inst);
            if (!a64::CanAdr(t - static_cast<int64_t>(tpc))) words = 2;
        } else if (IsLdrLiteral(inst)) {
            uint32_t form = 0;
            if (!DecodeLdrLiteralRegisterForm(inst, form)) {
                r.error = "unallocated literal load";
                return r;
            }
            words = form == 0 ? 1 : 3;  // PRFM is dropped, everything else becomes a 3-insn load
        }

        r.insn_offsets.push_back(static_cast<uint32_t>(cursor));
        cursor += static_cast<uint64_t>(words) * 4;
    }

    // Pass 2: emit.
    r.code.reserve(static_cast<size_t>(cursor) + 16);
    auto emit = [&](uint32_t inst) {
        uint8_t b[4];
        std::memcpy(b, &inst, 4);
        r.code.insert(r.code.end(), b, b + 4);
    };
    auto emit_far = [&](bool bl, uint64_t target, uint64_t at) {
        uint32_t seq[3];
        // ADRP is emitted at `at` itself, so its page delta must use that PC;
        // at+4 would be off by a page when the ADRP sits in a page's last word.
        a64::EmitMaterialize(seq, 17, target, at);
        emit(seq[0]);
        emit(seq[1]);
        emit(bl ? a64::Blr(17) : a64::Br(17));
    };

    for (uint32_t i = 0; i < count; i++) {
        const uint32_t inst = insns[i];
        const uint64_t pc = src + static_cast<uint64_t>(i) * 4;
        const uint64_t tpc = dst + r.insn_offsets[i];

        if (IsDirectBranch(inst)) {
            const int64_t raw = TargetOf(inst, pc);
            const bool internal = IsInternal(static_cast<uint64_t>(raw), src, src_end);
            const uint64_t target = internal ? dst + r.insn_offsets[(raw - static_cast<int64_t>(src)) / 4]
                                             : static_cast<uint64_t>(raw);
            const int64_t off = static_cast<int64_t>(target) - static_cast<int64_t>(tpc);
            if (a64::CanB(off)) {
                emit((inst & 0xFC000000u) | static_cast<uint32_t>(((off / 4) & 0x03FFFFFF)));
            } else {
                emit_far(IsBl(inst), target, tpc);
            }
        } else if (IsConditionalBranch(inst)) {
            const int64_t raw = TargetOf(inst, pc);
            const bool internal = IsInternal(static_cast<uint64_t>(raw), src, src_end);
            const uint64_t target = internal ? dst + r.insn_offsets[(raw - static_cast<int64_t>(src)) / 4]
                                             : static_cast<uint64_t>(raw);
            const int64_t off = static_cast<int64_t>(target) - static_cast<int64_t>(tpc + 4);
            uint32_t inverted;
            if (IsBCond(inst)) {
                uint32_t cond = inst & 0xF;
                if (cond >= 14u) {
                    // AL/NV: the branch is unconditional in A64.
                    const int64_t uoff = static_cast<int64_t>(target) - static_cast<int64_t>(tpc);
                    if (a64::CanB(uoff)) {
                        emit(a64::B(uoff));
                    } else {
                        emit_far(false, target, tpc);
                    }
                    continue;
                }
                inverted = (inst & ~0xFu) | ((cond ^ 1u) & 0xF);
            } else if (IsCBZ(inst) || IsCBNZ(inst)) {
                inverted = (inst & ~0x00FFFFE0u) ^ arm64::kTestBranchInvert;
            } else {
                inverted = (inst & ~0x0007FFE0u) ^ arm64::kTestBranchInvert;
            }
            if (a64::CanB(off)) {
                emit(inverted | arm64::EncodeImm19(8));
                emit(a64::B(off));
            } else {
                emit(inverted | arm64::EncodeImm19(16));
                emit_far(false, target, tpc + 4);
            }
        } else if (IsADR(inst)) {
            const int64_t t = static_cast<int64_t>(pc) + DecodeAdrImm(inst);
            const int rd = static_cast<int>(inst & 31);
            const int64_t off = t - static_cast<int64_t>(tpc);
            if (a64::CanAdr(off)) {
                emit(a64::Adr(rd, off));
            } else {
                uint32_t seq[2];
                a64::EmitMaterialize(seq, rd, static_cast<uint64_t>(t), tpc);
                emit(seq[0]);
                emit(seq[1]);
            }
        } else if (IsADRP(inst)) {
            const int64_t page =
                (static_cast<int64_t>(pc) & ~static_cast<int64_t>(0xFFF)) + DecodeAdrpImm(inst);
            const int rd = static_cast<int>(inst & 31);
            const int64_t pages = (page - (static_cast<int64_t>(tpc) & ~static_cast<int64_t>(0xFFF))) / 4096;
            if (!a64::CanAdrpPages(pages)) {
                r.error = "ADRP target outside +/-4GB";
                r.code.clear();
                r.valid = false;
                return r;
            }
            emit(a64::Adrp(rd, pages));
        } else if (IsLdrLiteral(inst)) {
            uint32_t form = 0;
            if (!DecodeLdrLiteralRegisterForm(inst, form)) {
                r.error = "unallocated literal load";
                r.code.clear();
                r.valid = false;
                return r;
            }
            if (form == 0) {  // PRFM: a hint, safe to drop
                emit(a64::kNop);
            } else {
                const uint32_t rt = inst & 31;
                const uint32_t scratch = (rt == 17) ? 16 : 17;
                const int64_t lit = static_cast<int64_t>(pc) + DecodeImm19(inst);
                uint32_t seq[2];
                a64::EmitMaterialize(seq, static_cast<int>(scratch), static_cast<uint64_t>(lit),
                                     tpc);
                emit(seq[0]);
                emit(seq[1]);
                emit((form & ~(0x1Fu << 5)) | (scratch << 5));
            }
        } else {
            emit(inst);
        }
    }

    const uint64_t at = dst + r.code.size();
    const int64_t off = static_cast<int64_t>(return_addr) - static_cast<int64_t>(at);
    if (a64::CanB(off)) {
        emit(a64::B(off));
    } else {
        emit_far(false, return_addr, at);
    }

    r.valid = true;
    return r;
}

}  // namespace sohook
