#pragma once

// Binary trace format ("QTRB"). One file per traced thread, little-endian,
// length-prefixed UTF-8 strings (u16 length). Repeated text (symbols and
// disassembly) is interned: a STR record carries the bytes once and the other
// records reference its u32 id (0 = empty string).
//
// Record layouts (all fields little-endian):
//
//   STR:    u8 kind=1 | u32 id | u16 len | bytes
//   META:   u8 kind=0 | u8 version | u16 reserved | u32 pid | u32 tid |
//           str module | str target | str sig | str modules |
//           u64 module_base | u64 tramp | u32 target_off | u32 patch_insns
//           (the four trailing fields exist in version >= 2 and locate the
//           hooked function + its trampoline for offline consumers)
//   INSN:   u8 kind=2 | u32 n | u64 pc | u32 sym_id | u32 asm_id |
//           u8 nchg | nchg*(u8 reg | u64 before | u64 after) | u8 flags
//   MEM:    u8 kind=3 | u32 n | u8 op(0=r,1=w) | u64 addr | u32 size |
//           u8 has_value | u64 value | u16 strlen | str
//   CALL:   u8 kind=4 | u32 n | u64 pc | u64 tgt | u32 sym_id |
//           8*u64 args | u8 nstr | nstr*(u8 idx | u16 len | bytes)
//   RET:    u8 kind=5 | u32 n | u64 pc | u64 x0 | u8 has_q0 | (16 bytes q0) |
//           u16 strlen | str
//   JNI:    u8 kind=6 | u32 n | u16 count | count*(u8 index | u8 type |
//           u16 len | bytes)
//   JNIRET: u8 kind=7 | u32 n | u16 len | str
//   END:    u8 kind=8 | u32 reason_id | u64 insns | u64 ret | u16 strlen | str
//   TRUNC:  u8 kind=9 | u64 total_bytes
//   BLOCK:  u8 kind=10 | u32 n | u64 pc | u64 end | u8 nchg |
//           nchg*(u8 reg | u64 before | u64 after)
//           (trace.granularity = block: one record per basic block entered,
//           [pc, end) is the block, the register changes are between this
//           entry and the previous one; the instructions themselves are not
//           recorded, the host reads them from the image)
//   MEMPC:  u8 kind=11 | u64 pc | u8 op(0=r,1=w) | u64 addr | u32 size |
//           u8 has_value | u64 value
//           (trace.granularity = block with trace.mem != none: one record per
//           access, `pc` is the instruction that made it. It follows the
//           BLOCK record of the block it belongs to; only blocks that were
//           actually recorded (not sampled out by trace.repeat) produce them,
//           so the size stays bounded by the block set plus trace.always)
//
// `str` in a record is an inline length-prefixed string; INSN/CALL reference
// interned strings by id.

#include <cstdint>

namespace qtrace::trace {

constexpr char kMagic[4] = {'Q', 'T', 'R', 'B'};
constexpr uint8_t kVersion = 2;

enum Kind : uint8_t {
    kMeta = 0,
    kStr = 1,
    kInsn = 2,
    kMem = 3,
    kCall = 4,
    kRet = 5,
    kJni = 6,
    kJniRet = 7,
    kEnd = 8,
    kTrunc = 9,
    kBlock = 10,
    kMemPc = 11,
};

enum InsnFlag : uint8_t {
    kInsnCall = 1 << 0,
    kInsnRet = 1 << 1,
    // Local flag (trace.syscalls): the instruction is SVC; a CALL-shaped
    // record with the syscall number/args follows it.
    kInsnSyscall = 1 << 2,
};

}  // namespace qtrace::trace
