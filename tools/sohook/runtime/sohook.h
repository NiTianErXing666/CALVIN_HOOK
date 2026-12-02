#pragma once

// Handler-side API of the offline patcher. Everything here is freestanding:
// the handler blob must not depend on libc, because it is linked into the
// target .so at a fixed vaddr and runs before any constructor of ours.

#include <stdint.h>

#if defined(__GNUC__)
#define SOHOOK_API __attribute__((visibility("hidden")))
#else
#define SOHOOK_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Formatted log to stderr (fd 2). A tiny formatter: %d %u %x %p %s %ld %lld %%.
SOHOOK_API void sohook_log(const char *fmt, ...);

// Runtime address of `symbol` in the loaded module `module` (soname), or NULL.
// Uses /proc/self/maps and the module's file symbol table.
SOHOOK_API void *sohook_resolve(const char *module, const char *symbol);

// Load bias of the .so this code was linked into.
SOHOOK_API uintptr_t sohook_base(void);

// Opaque to the compiler, so an address passed through it is materialised
// (ADRP+ADD, ±4 GiB) instead of being folded into a direct BL (±128 MiB).
// Without this, lld would add range-extension thunks for far originals and
// the blob's size would depend on where it is linked.
static inline void *sohook_indirect(void *p) {
    __asm__ volatile("" : "+r"(p));
    return p;
}

#ifdef __cplusplus
#define SOHOOK_CAST(type, expr) reinterpret_cast<type>(expr)
#else
#define SOHOOK_CAST(type, expr) ((type)(expr))
#endif

// The original function, as a callable of `type` (e.g. int (*)(int, int)).
// `name` is the hooked symbol; the patcher defines sohook_orig_<name> at the
// trampoline that runs the displaced instructions. The symbol is declared
// hidden on the spot: with default visibility clang would load its address
// through a GOT, which the blob does not have. `name` must be a C identifier.
// (A global variable's name is not mangled in C++, so this works from both.)
#define SOHOOK_ORIGINAL(name, type)                                                 \
    ({                                                                              \
        extern char sohook_orig_##name[] __attribute__((visibility("hidden")));     \
        SOHOOK_CAST(type, sohook_indirect((void *)sohook_orig_##name));             \
    })

#define SOHOOK_LOG(...) sohook_log(__VA_ARGS__)

#ifdef __cplusplus
}
#endif
