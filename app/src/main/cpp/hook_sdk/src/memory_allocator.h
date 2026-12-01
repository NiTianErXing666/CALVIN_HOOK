#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

// Pool of executable memory for trampolines and jump stubs.
//
// Memory is handed out by a bump allocator and never freed: a thread may still
// be executing inside a block after the hook that owns it is uninstalled.
class ExecMemoryAllocator {
public:
    static ExecMemoryAllocator &Shared();

    // `size` bytes of memory, 64-byte aligned, within `range` bytes of `near`.
    // Returns nullptr when no page can be placed that close.
    // The memory is zeroed and not executable until the first Write().
    void *Alloc(size_t size, uintptr_t near, size_t range);

    // Same, anywhere in the address space that has room. A range of zero in
    // Alloc() means "anywhere" as well; this is the explicit form.
    void *AllocAnywhere(size_t size);

    // Copy code into a block returned by Alloc(). Pages stay executable
    // throughout, so trampolines that share the page keep running.
    // Returns false if `addr` is not inside a block or mprotect fails.
    bool Write(void *addr, const void *code, size_t size);

private:
    ExecMemoryAllocator() = default;

    struct Block {
        uintptr_t base;
        size_t size;
        size_t used;
    };

    void *AllocateLocked(size_t size, uintptr_t lo, uintptr_t hi);
    void *MapInGap(size_t size, uintptr_t lo, uintptr_t hi);

    std::mutex mutex_;
    std::vector<Block> blocks_;  // guarded by mutex_
};
