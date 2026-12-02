#include "memory_allocator.h"
#include "logging.h"
#include "memory_map.h"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace {

constexpr size_t kAlignment = 64;  // one I-cache line per trampoline

size_t PageSize() {
    static const size_t page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    return page_size ? page_size : 4096;
}

size_t RoundUp(size_t value, size_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

}  // namespace

ExecMemoryAllocator &ExecMemoryAllocator::Shared() {
    static ExecMemoryAllocator instance;
    return instance;
}

void *ExecMemoryAllocator::Alloc(size_t size, uintptr_t near, size_t range) {
    if (size == 0) return nullptr;
    size = RoundUp(size, kAlignment);

    std::lock_guard lock(mutex_);

    // A zero range cannot be satisfied by any address inside it; it is the
    // caller asking for any address at all.
    if (range == 0) return AllocateLocked(size, 0, UINTPTR_MAX);
    const uintptr_t lo = near > range ? near - range : 0;
    const uintptr_t hi = near + range;
    return AllocateLocked(size, lo, hi);
}

void *ExecMemoryAllocator::AllocAnywhere(size_t size) {
    if (size == 0) return nullptr;
    size = RoundUp(size, kAlignment);
    std::lock_guard lock(mutex_);
    return AllocateLocked(size, 0, UINTPTR_MAX);
}

void *ExecMemoryAllocator::AllocateLocked(size_t size, uintptr_t lo, uintptr_t hi) {

    // Reuse a page that already has room and is close enough.
    for (auto &block : blocks_) {
        const uintptr_t at = block.base + block.used;
        if (block.size - block.used < size) continue;
        if (at < lo || at > hi) continue;
        block.used += size;
        return reinterpret_cast<void *>(at);
    }

    return MapInGap(size, lo, hi);
}

// Maps a fresh block into the first gap of the address space that is large
// enough and inside [lo, hi].
void *ExecMemoryAllocator::MapInGap(size_t size, uintptr_t lo, uintptr_t hi) {
    std::vector<MemoryRegion> regions;
    if (!ReadMemoryRegions(regions)) return nullptr;

    const size_t page_size = PageSize();
    const size_t mapped_size = RoundUp(size, page_size);

    auto try_gap = [&](uintptr_t gap_start, uintptr_t gap_end) -> void * {
        uintptr_t at = std::max(RoundUp(gap_start, page_size), RoundUp(lo, page_size));
        if (at > hi || at > gap_end || gap_end - at < mapped_size) return nullptr;

        // NOREPLACE never clobbers an existing mapping. Kernels that predate
        // it reject the flag with EINVAL; only then is MAP_FIXED safe to use.
        void *p = mmap(reinterpret_cast<void *>(at), mapped_size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == MAP_FAILED) {
            if (errno != EINVAL) return nullptr;
            p = mmap(reinterpret_cast<void *>(at), mapped_size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
            if (p == MAP_FAILED) return nullptr;
        }

        Block block{reinterpret_cast<uintptr_t>(p), mapped_size, size};
        blocks_.push_back(block);
        LOGD("ExecMemoryAllocator: mapped %zu bytes at %p", mapped_size, p);
        return reinterpret_cast<void *>(block.base);
    };

    uintptr_t cursor = std::max<uintptr_t>(lo, page_size);
    for (const auto &region : regions) {
        if (cursor > hi) break;
        if (region.start > cursor) {
            if (void *p = try_gap(cursor, region.start)) return p;
        }
        cursor = std::max(cursor, region.end);
    }
    if (cursor <= hi) {
        return try_gap(cursor, UINTPTR_MAX);
    }
    return nullptr;
}

void *ExecMemoryAllocator::AllocInCave(size_t size, uintptr_t near, size_t range) {
    if (size == 0) return nullptr;
    std::lock_guard lock(mutex_);

    std::vector<MemoryRegion> regions;
    if (!ReadMemoryRegions(regions)) return nullptr;
    const size_t wanted = RoundUp(size, 8);
    for (auto it = regions.rbegin(); it != regions.rend(); ++it) {
        const MemoryRegion &mapping = *it;
        // Only padding at the end of a mapped file counts, and it has to be readable to be
        // checked: anonymous executable memory is usually JIT code, whose zeros are
        // somebody's next method.
        if (!mapping.executable || !mapping.readable || !mapping.file_backed) continue;
        if (wanted > mapping.end - mapping.start) continue;
        if (mapping.end > near + range || mapping.end - wanted < near - range) continue;
        // Several caves can share one tail: they are taken from its end downwards.
        auto cursor = cave_cursor_.find(mapping.end);
        const uintptr_t top = cursor == cave_cursor_.end() ? mapping.end : cursor->second;
        if (top < mapping.start + wanted) continue;
        const uintptr_t at = top - wanted;
        const auto *bytes = reinterpret_cast<const uint8_t *>(at);
        bool zeros = true;
        for (size_t i = 0; i < wanted; i++) zeros &= bytes[i] == 0;
        if (!zeros) continue;

        if (cursor == cave_cursor_.end()) cave_cursor_.emplace(mapping.end, at);
        else cursor->second = at;
        blocks_.push_back(Block{at, wanted, wanted});
        LOGD("ExecMemoryAllocator: %zu bytes of cave at %p", size, (void *) at);
        return reinterpret_cast<void *>(at);
    }
    return nullptr;
}

bool ExecMemoryAllocator::Write(void *addr, const void *code, size_t size) {
    std::lock_guard lock(mutex_);

    const uintptr_t at = reinterpret_cast<uintptr_t>(addr);
    bool inside = false;
    for (const auto &block : blocks_) {
        if (at >= block.base && at + size <= block.base + block.used) {
            inside = true;
            break;
        }
    }
    if (!inside) return false;

    const size_t page_size = PageSize();
    const uintptr_t page_start = at & ~(page_size - 1);
    const uintptr_t page_end = RoundUp(at + size, page_size);

    // Write permission is only added for the copy; the block ends up RX.
    if (mprotect(reinterpret_cast<void *>(page_start), page_end - page_start,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        LOGE("ExecMemoryAllocator: mprotect RWX failed for %p", addr);
        return false;
    }
    memcpy(addr, code, size);
    if (mprotect(reinterpret_cast<void *>(page_start), page_end - page_start,
                 PROT_READ | PROT_EXEC) != 0) {
        LOGE("ExecMemoryAllocator: mprotect RX failed for %p", addr);
        return false;
    }

    __builtin___clear_cache(reinterpret_cast<char *>(addr),
                            reinterpret_cast<char *>(addr) + size);
    return true;
}
