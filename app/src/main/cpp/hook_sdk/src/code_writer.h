#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include "arm64_constants.h"

namespace arm64 {

// Growable buffer for emitted AArch64 code.
// The buffer is always copied to a 16-byte aligned address, so alignment inside
// the buffer mirrors alignment in memory.
class CodeWriter {
public:
    size_t size() const { return buf_.size(); }
    const uint8_t *data() const { return buf_.data(); }

    void Emit(uint32_t inst) {
        uint8_t bytes[4];
        memcpy(bytes, &inst, 4);
        buf_.insert(buf_.end(), bytes, bytes + 4);
    }

    void EmitNop() { Emit(kNop); }

    // Pad with NOPs so the next emit lands on an `alignment`-byte boundary.
    void Align(size_t alignment) {
        while (buf_.size() % alignment != 0) EmitNop();
    }

    // --- Direct branches ---
    // `dst` is the runtime address the buffer will be executed at.

    // True when a B emitted at the current end of the buffer can reach `target`.
    bool CanEmitB(uintptr_t dst, uint64_t target) const {
        return InRange(static_cast<int64_t>(target) - static_cast<int64_t>(dst + buf_.size()),
                       kBRange);
    }

    // B target. The caller must have checked CanEmitB().
    void EmitB(uintptr_t dst, uint64_t target) {
        int64_t offset = static_cast<int64_t>(target) - static_cast<int64_t>(dst + buf_.size());
        Emit(kB | EncodeImm26(offset));
    }

    // --- Literal loads ---
    // Literal values live after the last instruction that can fall through, so
    // code never executes them.

    // Emit `LDR Xt, label` with a zero displacement and return the offset of
    // the instruction so it can be pointed at a literal later.
    size_t EmitLdrLiteralPlaceholder(int rt) {
        size_t offset = buf_.size();
        Emit(kLdrLitX | static_cast<uint32_t>(rt & 31));
        return offset;
    }

    // Append an 8-byte literal (padding the code to an 8-byte boundary first)
    // and return its offset.
    size_t EmitLiteral(uint64_t value) {
        Align(8);
        size_t offset = buf_.size();
        uint8_t bytes[8];
        memcpy(bytes, &value, 8);
        buf_.insert(buf_.end(), bytes, bytes + 8);
        return offset;
    }

    // Point a placeholder LDR (literal) at a literal previously appended.
    void FixupLdrLiteral(size_t ldr_offset, size_t literal_offset) {
        uint32_t inst;
        memcpy(&inst, buf_.data() + ldr_offset, 4);
        int64_t disp = static_cast<int64_t>(literal_offset) - static_cast<int64_t>(ldr_offset);
        inst = (inst & ~0x00FFFFE0u) | EncodeImm19(disp);
        memcpy(buf_.data() + ldr_offset, &inst, 4);
    }

    // LDR X17, =target ; BR X17. Returns the offset of the LDR.
    // The matching literal must be appended after this sequence.
    size_t EmitLdrX17Branch() {
        size_t ldr = EmitLdrLiteralPlaceholder(kRegX17);
        Emit(kBr | (kRegX17 << 5));
        return ldr;
    }

    void EmitMovFromX17(int rd) {
        Emit(kMovFromX17Base | static_cast<uint32_t>(rd & 31));
    }

private:
    std::vector<uint8_t> buf_;
};

}  // namespace arm64
