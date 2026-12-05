// Simpler VMP-hardening target for amice (`-fpass-plugin=libamice.so`).
// Kept separate from vmp_target.c so the VMPacker fixture stays stable.
#include <stdint.h>

__attribute__((noinline, annotate("+vm_virtualize")))
uint64_t amice_hash(const uint8_t *data, uint32_t len) {
    uint32_t h = 0x811c9dc5u;
    for (uint32_t i = 0; i < len; i++) {
        h = (h ^ data[i]) * 0x01000193u;
    }
    return h;
}

__attribute__((noinline)) uint64_t amice_selftest(void) {
    static const uint8_t kData[] = "amice-payload";
    return amice_hash(kData, (uint32_t)sizeof(kData) - 1);
}
