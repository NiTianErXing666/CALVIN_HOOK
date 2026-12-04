#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/types.h>

namespace qtrace {

// True when [addr, addr+len) is fully inside one readable mapping of this
// process. Never dereferences anything itself.
bool IsReadable(uint64_t addr, size_t len);

// Reads up to `len` bytes from our own address space. Unlike a plain memcpy
// this cannot fault: the kernel reports unmapped pages (partial reads return
// the readable prefix). Returns the number of bytes read, or -1 when the range
// is not readable at all.
ssize_t SafeReadMemory(uint64_t addr, void* out, size_t len);

// Looks at a register/memory value and, when it looks like a string, writes a
// printable form into `out` ("hello", 'ABCD'). `cap` should be >= 80.
// Returns false when the value has no recognizable string form.
bool DescribeValue(uint64_t value, char* out, size_t cap);

// Pointer-string heuristic alone: [value] is readable, up to 64 bytes, all
// printable (or \t\r\n), NUL terminated within the window and at least 3
// characters long.
bool DescribePointerString(uint64_t value, char* out, size_t cap);

// Four printable ASCII bytes in the low 32 bits: 0x44434241 -> 'ABCD'.
bool DescribeFourCc(uint64_t value, char* out, size_t cap);

}  // namespace qtrace
