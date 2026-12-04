// Entry trampoline shared by every hooked target.
//
// The per-target thunk loads the TargetDesc into x9 and branches here with the
// caller's registers, sp and lr intact. We snapshot the state, switch to a
// per-thread dispatch stack (so the traced function keeps the real stack for
// its own frames), let the C++ dispatcher run QBDI, then either return the
// traced result or - for a reentrant call - restore the registers and jump to
// the original trampoline.
//
// EntryCtx offsets must match device/common.h.

    .text
    .p2align 4

    .global qtrace_entry_common
    .hidden qtrace_entry_common
    .type   qtrace_entry_common, %function
qtrace_entry_common:
    bti     jc
    sub     sp, sp, #272
    stp     q0, q1, [sp, #0]
    stp     q2, q3, [sp, #32]
    stp     q4, q5, [sp, #64]
    stp     q6, q7, [sp, #96]
    stp     x0, x1, [sp, #128]
    stp     x2, x3, [sp, #144]
    stp     x4, x5, [sp, #160]
    stp     x6, x7, [sp, #176]
    str     x8, [sp, #192]
    str     x18, [sp, #200]
    str     x9, [sp, #264]           // TargetDesc*
    stp     x29, x30, [sp, #208]
    add     x10, sp, #272
    str     x10, [sp, #224]          // sp at entry (the caller's stack)
    mrs     x10, fpcr
    str     x10, [sp, #232]
    mrs     x10, fpsr
    str     x10, [sp, #240]

    // Ask for the dispatch stack top (0 means "already inside a dispatch, stay
    // on the current stack"). Clobbers x0-x18, but they are saved in the ctx.
    bl      qtrace_prepare_entry
    mov     x2, x0
    ldr     x0, [sp, #264]           // TargetDesc*
    mov     x1, sp                   // EntryCtx*
    bl      qtrace_run_helper        // returns the dispatch result ctx
    mov     x9, x0

    ldr     x10, [x9, #248]          // action
    cbnz    x10, .Lqtrace_call_orig

    // Traced: return x0/x1 and v0-v3 from the VM state, restore x18 and the
    // FP control registers the caller expects to be preserved.
    ldr     x10, [x9, #224]
    ldr     x18, [x9, #200]
    ldr     x11, [x9, #232]
    msr     fpcr, x11
    ldr     x11, [x9, #240]
    msr     fpsr, x11
    ldr     x29, [x9, #208]
    ldr     x30, [x9, #216]
    ldp     x0, x1, [x9, #128]
    ldp     q0, q1, [x9, #0]
    ldp     q2, q3, [x9, #32]
    mov     sp, x10
    ret

    // Reentrant call: run the original code natively.
.Lqtrace_call_orig:
    ldr     x10, [x9, #224]
    ldr     x29, [x9, #208]
    ldr     x30, [x9, #216]
    ldr     x8, [x9, #192]
    ldr     x18, [x9, #200]
    ldp     q0, q1, [x9, #0]
    ldp     q2, q3, [x9, #32]
    ldp     q4, q5, [x9, #64]
    ldp     q6, q7, [x9, #96]
    ldp     x0, x1, [x9, #128]
    ldp     x2, x3, [x9, #144]
    ldp     x4, x5, [x9, #160]
    ldp     x6, x7, [x9, #176]
    ldr     x11, [x9, #256]          // original trampoline
    mov     sp, x10
    br      x11

    .size qtrace_entry_common, .-qtrace_entry_common

// x0 = TargetDesc*, x1 = EntryCtx* on the real stack.
// Switches to the thread's dispatch stack, calls qtrace_dispatch, switches
// back and returns the result context pointer.
    .global qtrace_run_helper
    .hidden qtrace_run_helper
    .type   qtrace_run_helper, %function
qtrace_run_helper:
    // x0 = TargetDesc*, x1 = EntryCtx*, x2 = dispatch stack top (0 = nested).
    cbz     x2, .Lqtrace_nested

    // Outermost entry: nothing may stay live on the real stack while the
    // traced function runs there (its frames would overwrite it), so the
    // saved registers go on the dispatch stack, above the dispatcher's frames.
    mov     x9, sp                   // real stack pointer to restore
    mov     sp, x2
    sub     sp, sp, #64
    stp     x19, x20, [sp, #0]
    stp     x29, x30, [sp, #16]
    str     x9, [sp, #32]
    mov     x19, x0
    mov     x20, x1
    mov     x0, x19
    mov     x1, x20
    bl      qtrace_dispatch
    ldr     x9, [sp, #32]
    ldp     x29, x30, [sp, #16]
    ldp     x19, x20, [sp, #0]
    mov     sp, x9
    ret

    // Reentrant entry (already inside a VM run): the dispatcher only copies the
    // context and returns "call the original", so its frames on the current
    // stack vanish before the original code runs.
.Lqtrace_nested:
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    stp     x19, x20, [sp, #-16]!
    mov     x19, x0
    mov     x20, x1
    mov     x0, x19
    mov     x1, x20
    bl      qtrace_dispatch
    ldp     x19, x20, [sp], #16
    ldp     x29, x30, [sp], #16
    ret
    .size qtrace_run_helper, .-qtrace_run_helper
