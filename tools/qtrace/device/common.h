#pragma once

// Types shared between the generated entry thunk, entry.S and the C++ code.
// The EntryCtx layout is part of the assembly ABI: field offsets are fixed
// (see the kCtx* constants) and must never be reordered.

#include <cstddef>
#include <cstdint>

namespace qtrace {

enum RetKind : uint32_t {
    kRetInt = 0,
    kRetVoid = 1,
    kRetFloat = 2,
    kRetDouble = 3,
    kRetObject = 4,
};

// What the stub must do after qtrace_dispatch returns.
enum DispatchAction : uint64_t {
    kActionTraced = 0,   // run happened: restore and return x0/q0
    kActionCallOrig = 1, // reentrant call: restore registers and jump to `tramp`
};

struct alignas(16) EntryCtx {
    uint64_t q[8][2]; // 0..127   v0 - v7 (FP arguments and return value)
    uint64_t x[9];    // 128..199 x0 - x8 (x8 = indirect result)
    uint64_t x18;     // 200      platform register (shadow call stack)
    uint64_t x29;     // 208      frame pointer at entry
    uint64_t x30;     // 216      link register at entry (the real return address)
    uint64_t sp;      // 224      stack pointer at entry
    uint64_t fpcr;    // 232
    uint64_t fpsr;    // 240
    uint64_t action;  // 248      DispatchAction
    uint64_t tramp;   // 256      original entry (hook trampoline) for reentrancy
    uint64_t desc;    // 264      TargetDesc* (reloaded after the prepare call)
    uint64_t x9_17[9]; // 272     x9 - x17 captured by the thunk's 80-byte frame
    // 344: the callee-saved registers. A traced run starts them at the
    // caller's live values (not zero) and the caller gets its own values
    // back: the callee-saved contract holds whatever the guest did.
    uint64_t x19_28[10]; // 344 x19 - x28
};

constexpr size_t kCtxQ = 0;
constexpr size_t kCtxX = 128;
constexpr size_t kCtxX18 = 200;
constexpr size_t kCtxX29 = 208;
constexpr size_t kCtxX30 = 216;
constexpr size_t kCtxSp = 224;
constexpr size_t kCtxFpcr = 232;
constexpr size_t kCtxFpsr = 240;
constexpr size_t kCtxAction = 248;
constexpr size_t kCtxTramp = 256;
constexpr size_t kCtxDesc = 264;
constexpr size_t kCtxX9 = 272;
constexpr size_t kCtxX19 = 344;
constexpr size_t kCtxSize = 432;  // sizeof(EntryCtx), 16-byte aligned

static_assert(offsetof(EntryCtx, q) == kCtxQ, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, x) == kCtxX, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, x18) == kCtxX18, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, x29) == kCtxX29, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, x30) == kCtxX30, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, sp) == kCtxSp, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, fpcr) == kCtxFpcr, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, fpsr) == kCtxFpsr, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, action) == kCtxAction, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, tramp) == kCtxTramp, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, desc) == kCtxDesc, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, x9_17) == kCtxX9, "EntryCtx ABI");
static_assert(offsetof(EntryCtx, x19_28) == kCtxX19, "EntryCtx ABI");
static_assert(sizeof(EntryCtx) == kCtxSize, "EntryCtx ABI");
static_assert(alignof(EntryCtx) >= 16, "EntryCtx ABI");

// The hook engine's trampoline (bti + relocated instruction + branch) is
// always smaller than this; used to attribute its instructions.
constexpr uint64_t kTrampolineBytes = 64;

// One per hooked target. The thunk loads its address into x9 and branches to
// qtrace_entry_common; only C code reads the fields.
struct TargetDesc {
    uint64_t target;      // hooked function address
    uint64_t tramp;       // original entry returned by HookInstall
    uint64_t module_base; // load base of the target's module (0 if unknown)
    uint64_t target_off;  // target - module_base
    uint32_t patch_insns; // 1..3 instructions relocated into the trampoline
    uint32_t ret_kind;    // RetKind
    char module[64];
    char symbol[96];
    char signature[128];
};

}  // namespace qtrace
