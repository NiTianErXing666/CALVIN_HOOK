#include "relocator.h"
#include "code_writer.h"
#include "logging.h"

namespace arm64 {

namespace {

struct PendingLiteral {
    size_t ldr_offset;
    uint64_t value;
};

// Second load of a relocated LDR (literal): LDR <type> Rt, [X17].
// Returns true with `out` = 0 for PRFM (literal), which is only a hint and is dropped.
bool DecodeLdrLiteralRegisterForm(uint32_t inst, uint32_t &out) {
    uint32_t opc = inst >> 30;    // bits 31:30
    uint32_t v = (inst >> 26) & 1; // 0: integer, 1: SIMD&FP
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
    out = base | (kRegX17 << 5) | rt;
    return true;
}

}  // namespace

std::vector<uint8_t> BuildAbsoluteJump(uint64_t target) {
    CodeWriter w;
    size_t ldr = w.EmitLdrX17Branch();
    w.FixupLdrLiteral(ldr, w.EmitLiteral(target));
    return {w.data(), w.data() + w.size()};
}

RelocatedCode RelocateInstructions(uintptr_t src, uint32_t count, uintptr_t dst,
                                   uint64_t return_addr) {
    RelocatedCode result;
    if (count == 0) return result;

    const uint32_t *instructions = reinterpret_cast<const uint32_t *>(src);
    CodeWriter w;
    std::vector<PendingLiteral> literals;

    for (uint32_t i = 0; i < count; i++) {
        const uint32_t inst = instructions[i];
        const uint64_t pc = src + static_cast<uint64_t>(i) * 4;

        // Load an absolute address into a register: LDR reg, =address.
        auto emit_load_address = [&](int reg, uint64_t address) {
            literals.push_back({w.EmitLdrLiteralPlaceholder(reg), address});
        };

        // Unconditional branch to `target`:
        //   in reach:     B target
        //   out of reach: LDR X17, =target ; BR X17
        auto emit_unconditional = [&](uint64_t target) {
            if (w.CanEmitB(dst, target)) {
                w.EmitB(dst, target);
            } else {
                literals.push_back({w.EmitLdrX17Branch(), target});
            }
        };

        // Conditional branch to `target`. `inverted` is the same test with the
        // opposite outcome and a zero displacement.
        //
        //   in reach:     B.inverted +8   ; B target          (no register clobber)
        //   out of reach: B.inverted +12  ; LDR X17, =target ; BR X17
        auto emit_conditional = [&](uint32_t inverted, uint64_t target) {
            const size_t at = w.size();
            const uint64_t branch_at = dst + at + 4;
            if (InRange(static_cast<int64_t>(target) - static_cast<int64_t>(branch_at),
                        kBRange)) {
                w.Emit(inverted | EncodeImm19(8));
                w.Emit(kB | EncodeImm26(static_cast<int64_t>(target) -
                                        static_cast<int64_t>(branch_at)));
            } else {
                w.Emit(inverted | EncodeImm19(12));
                literals.push_back({w.EmitLdrX17Branch(), target});
            }
        };

        if (IsB(inst) || IsBl(inst)) {
            const uint64_t target = pc + static_cast<uint64_t>(DecodeImm26(inst));
            if (IsBl(inst)) {
                // BL overwrites LR with the address after itself; the callee
                // must return there, not to the target.
                emit_load_address(kRegLR, pc + 4);
                if (w.CanEmitB(dst, target)) {
                    w.EmitB(dst, target);
                } else {
                    emit_load_address(kRegX17, target);
                    w.Emit(kBlr | (kRegX17 << 5));
                }
            } else {
                emit_unconditional(target);
            }
        } else if (IsBCond(inst)) {
            const uint32_t cond = inst & 0xF;
            const uint64_t target = pc + static_cast<uint64_t>(DecodeImm19(inst));
            if (cond >= 14u) {
                // AL and NV are both "always" in A64: nothing to invert.
                emit_unconditional(target);
            } else {
                const uint32_t base = inst & ~0x00FFFFEFu;
                emit_conditional(base | (cond ^ 1), target);
            }
        } else if (IsCBZ(inst) || IsCBNZ(inst)) {
            // CBZ <-> CBNZ differ in bit 24
            emit_conditional((inst & ~0x00FFFFE0u) ^ kTestBranchInvert,
                             pc + static_cast<uint64_t>(DecodeImm19(inst)));
        } else if (IsTBZ(inst) || IsTBNZ(inst)) {
            // TBZ <-> TBNZ differ in bit 24
            emit_conditional((inst & ~0x0007FFE0u) ^ kTestBranchInvert,
                             pc + static_cast<uint64_t>(DecodeImm14(inst)));
        } else if (IsLdrLiteral(inst)) {
            uint32_t load = 0;
            if (!DecodeLdrLiteralRegisterForm(inst, load)) {
                LOGE("Relocate: unallocated literal load 0x%08x at %p", inst,
                     reinterpret_cast<void *>(pc));
                return result;
            }
            if (load == 0) {  // PRFM (literal): a hint, safe to drop
                w.EmitNop();
            } else {
                emit_load_address(kRegX17, pc + static_cast<uint64_t>(DecodeImm19(inst)));
                w.Emit(load);
            }
        } else if (IsADR(inst)) {
            emit_load_address(kRegX17, pc + static_cast<uint64_t>(DecodeAdrImm(inst)));
            w.EmitMovFromX17(static_cast<int>(inst & 31));
        } else if (IsADRP(inst)) {
            const uint64_t page = (pc & ~0xFFFULL) + static_cast<uint64_t>(DecodeAdrpImm(inst));
            emit_load_address(kRegX17, page);
            w.EmitMovFromX17(static_cast<int>(inst & 31));
        } else {
            // Not PC-relative: position independent, copy as is.
            w.Emit(inst);
        }
    }

    // Hand control back to the original code. A direct B keeps the trampoline
    // register transparent and BTI-safe; callers place it within B range.
    if (!w.CanEmitB(dst, return_addr)) {
        LOGE("Relocate: return address %p out of B range from %p",
             reinterpret_cast<void *>(return_addr), reinterpret_cast<void *>(dst));
        return result;
    }
    w.EmitB(dst, return_addr);

    w.Align(8);
    for (const auto &literal : literals) {
        w.FixupLdrLiteral(literal.ldr_offset, w.EmitLiteral(literal.value));
    }

    result.code.assign(w.data(), w.data() + w.size());
    result.valid = true;
    return result;
}

}  // namespace arm64
