// VMP-hardening target for amice (`-fpass-plugin=libamice.so`, see test/vmp/README.md).
// Kept separate from vmp_target.c so the VMPacker fixture stays stable.
#include <stdint.h>

// Pure arithmetic: amice virtualizes this into its VM. What remains in the
// module is a short wrapper that calls the interpreter, so tracing this
// function once is enough for the pipeline to find and decompile the rest.
__attribute__((noinline, annotate("+vm_virtualize")))
uint64_t amice_mix(uint64_t a, uint64_t b) {
    uint64_t x = a * 0x9e3779b97f4a7c15ull;
    x ^= b + 0x1234567ull;
    x = (x << 7) | (x >> 57);
    return x;
}

// Array + loop form: amice skips this one ("only integer/float constants ...
// can be materialized", visible with RUST_LOG=amice=debug). Kept as the
// negative example.
__attribute__((noinline, annotate("+vm_virtualize")))
uint64_t amice_hash(const uint8_t *data, uint32_t len) {
    uint32_t h = 0x811c9dc5u;
    for (uint32_t i = 0; i < len; i++) {
        h = (h ^ data[i]) * 0x01000193u;
    }
    return h;
}

__attribute__((noinline)) uint64_t amice_selftest(void) {
    return amice_mix(3, 5);
}
