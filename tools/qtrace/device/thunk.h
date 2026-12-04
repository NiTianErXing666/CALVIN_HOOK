#pragma once

#include <cstddef>
#include <cstdint>

namespace qtrace {

// Emits the per-target entry thunk into executable memory:
//
//   movz/movk x9,  #desc
//   movz/movk x10, #qtrace_entry_common
//   br        x10
//
// `desc` and `entry_common` are runtime addresses. When `near` is non-zero the
// block is allocated within ~1 GiB of it (so the hook gate's branch reaches
// it), otherwise anywhere. Returns the code pointer (never freed) or nullptr
// on allocation failure; `size` gets the byte size.
void* BuildEntryThunk(const void* desc, const void* entry_common, uint64_t near, size_t* size);

}  // namespace qtrace
