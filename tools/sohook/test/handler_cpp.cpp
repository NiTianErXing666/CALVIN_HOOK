// C++ handler example: same API, the cast helper is C++-aware. Not built by
// default; patch with `--source test/handler_cpp.cpp`.
#include "sohook.h"

extern "C" int target_ret_hook(int a) {
    int r = SOHOOK_ORIGINAL(target_ret, int (*)(int))(a);
    SOHOOK_LOG("cpp: target_ret(%d) -> %d", a, r);
    return r + 100;
}
