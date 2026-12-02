#include "sohook.h"

// No declaration needed for sohook_orig_*: SOHOOK_ORIGINAL declares it.

int target_add_hook(int a, int b) {
    int r = SOHOOK_ORIGINAL(target_add, int (*)(int, int))(a, b);
    SOHOOK_LOG("target_add(%d, %d) -> %d", a, b, r);
    return r + 1;
}

// Second handler in the same source: the patcher must put both in one blob.
// Also exercises the runtime API a handler is expected to use: the module's
// own load bias and a lazy symbol lookup in another loaded library.
int target_global_hook(void) {
    int r = SOHOOK_ORIGINAL(target_global, int (*)(void))();
    int (*getpid_fn)(void) = sohook_resolve("libc.so", "getpid");
    int pid = getpid_fn ? getpid_fn() : -1;
    SOHOOK_LOG("target_global() -> %d (bias=0x%x getpid=%d)", r, (unsigned)sohook_base(), pid);
    return r * 2;
}
