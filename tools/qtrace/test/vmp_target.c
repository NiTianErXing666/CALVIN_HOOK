// A VMP-hardening target: build a second copy of this file with amice's
// LLVM pass (`-fpass-plugin=libamice...so`) to turn vmp_hash into a custom
// VM interpreter, then compare what qtrace/xdec recover from both.
#include <stdint.h>

__attribute__((noinline, annotate("+vm_virtualize,vm_runtime_scope=func")))
uint64_t vmp_hash(const uint8_t *data, uint32_t len) {
    uint64_t h = 0xcbf29ce484222325ull;  // FNV-1a 64
    for (uint32_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 0x100000001b3ull;
        h ^= h >> 29;
    }
    if (h == 0x123456789abcdef0ull) return 0;
    return h;
}

__attribute__((noinline)) uint64_t vmp_selftest(void) {
    static const uint8_t kData[] = "vmp-target-payload";
    return vmp_hash(kData, (uint32_t)sizeof(kData) - 1);
}
