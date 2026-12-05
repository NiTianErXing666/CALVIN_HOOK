// A tiny register VM used as a stand-in for a VMP interpreter: the qtrace
// xdec pipeline should rediscover its dispatcher and its handlers from a
// trace alone. It is direct-threaded (a handler-address table + `br`), the
// same shape as many commercial VM protectors, so the dispatcher shows up as
// one indirect branch whose target depends on the opcode.
#include <stdint.h>

enum {
    VM_HALT = 0,
    VM_MOV = 1,
    VM_ADD = 2,
    VM_XOR = 3,
    VM_ST = 4,
    VM_LD = 5,
    VM_NOP6 = 6,
    VM_NOP7 = 7,
    VM_NOP8 = 8,
    VM_NOP9 = 9,
    VM_NOP10 = 10,
    VM_NOP11 = 11,
    VM_NOP12 = 12,
};

// code: [op][imm]...; regs: 8 x 64-bit virtual registers; acc is the VM
// accumulator. Returns the accumulator at HALT. noinline keeps the
// interpreter visible to the tracer.
__attribute__((noinline)) uint64_t vm_run(const uint8_t *code, uint32_t n, uint64_t *regs) {
    static const void *const kHandlers[] = {
        &&op_halt, &&op_mov, &&op_add, &&op_xor, &&op_st, &&op_ld,
        &&op_nop,  &&op_nop, &&op_nop, &&op_nop, &&op_nop, &&op_nop, &&op_nop,
    };
    uint32_t pc = 0;
    uint64_t acc = 0;
    uint32_t op;

#define VM_NEXT()                          \
    do {                                   \
        if (pc >= n) return acc;           \
        op = code[pc++];                   \
        if (op >= sizeof(kHandlers) / sizeof(kHandlers[0])) return ~0ull; \
        goto *kHandlers[op];               \
    } while (0)

    VM_NEXT();
op_halt:
    return acc;
op_mov:
    acc = code[pc++];
    VM_NEXT();
op_add:
    acc += regs[code[pc++] & 7];
    VM_NEXT();
op_xor:
    acc ^= (uint64_t)code[pc++] * 0x9e3779b97f4a7c15ull;
    VM_NEXT();
op_st:
    regs[code[pc++] & 7] = acc;
    VM_NEXT();
op_ld:
    acc = regs[code[pc++] & 7];
    VM_NEXT();
op_nop:
    acc += op;
    VM_NEXT();
#undef VM_NEXT
}

// Fixed program: acc=5; r0=acc; acc=3; acc+=r0; acc^=2*K; r1=acc; acc=r1; halt.
__attribute__((noinline)) uint64_t vm_selftest(uint64_t *out_r0, uint64_t *out_r1) {
    static const uint8_t kCode[] = {
        VM_MOV, 5,
        VM_ST,  0,
        VM_MOV, 3,
        VM_ADD, 0,
        VM_XOR, 2,
        VM_ST,  1,
        VM_LD,  1,
        VM_HALT,
    };
    uint64_t regs[8] = {0};
    uint64_t ret = vm_run(kCode, (uint32_t)sizeof(kCode), regs);
    *out_r0 = regs[0];
    *out_r1 = regs[1];
    return ret;
}
