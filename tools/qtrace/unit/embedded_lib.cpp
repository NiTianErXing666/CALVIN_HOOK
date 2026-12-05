// A tiny exported function; test_embedded_elf packs the built .so into a ZIP.
extern "C" __attribute__((visibility("default"))) int kv_embedded_fn(int x) {
    return x + 41;
}
