#pragma once

#include <cstddef>

// Overwrite `size` bytes of code at `target` and flush the instruction cache.
// The range must lie inside a single executable mapping, and the mapping keeps
// its original protection afterwards. Returns 0 on success, -1 on failure.
int PatchCode(void *target, const void *patch, size_t size);
