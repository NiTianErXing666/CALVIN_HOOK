#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Public API of the inline hook engine. Everything else the library contains
// is hidden, so these are the only symbols it exports (besides JNI_OnLoad).

#if defined(__GNUC__)
#define HOOK_API __attribute__((visibility("default")))
#else
#define HOOK_API
#endif

enum {
    HOOK_OK = 0,
    HOOK_ERR_ARG = -1,             // null or unaligned argument
    HOOK_ERR_ALREADY_HOOKED = -2,  // target already has a hook
    HOOK_ERR_NOT_EXECUTABLE = -3,  // target is not inside a readable, executable mapping
    HOOK_ERR_UNSUPPORTED = -4,     // the instruction cannot be relocated
    HOOK_ERR_ALLOC = -5,           // no executable memory close enough to the target
    HOOK_ERR_PROTECT = -6,         // mprotect failed
    HOOK_ERR_NOT_FOUND = -7,       // target is not hooked
};

// Install an inline hook: calls to `target` run `replace` instead, with the
// same arguments and return value. `*orig_func` receives a callable
// trampoline that runs the original `target`. Thread-safe.
HOOK_API int HookInstall(void *target, void *replace, void **orig_func);

// Remove a hook installed by HookInstall() and restore the original instruction.
HOOK_API int HookUninstall(void *target);

HOOK_API int HookIsHooked(void *target);

// Address of `symbol` in the loaded module `module` (soname, e.g. "libart.so"),
// or in any loaded module when `module` is NULL. Symbol tables are read from
// the module's file, so non-exported symbols are found as well.
// Returns NULL if not found.
HOOK_API void *HookResolveSymbol(const char *module, const char *symbol);

// Static description of a Hook*() return code.
HOOK_API const char *HookStrError(int code);

#ifdef __cplusplus
}
#endif
