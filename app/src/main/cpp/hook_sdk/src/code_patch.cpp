#include "code_patch.h"
#include "logging.h"
#include "memory_map.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstring>

namespace {

size_t PageSize() {
    static const size_t page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    return page_size ? page_size : 4096;
}

int ProtectionOf(const MemoryRegion &region) {
    int prot = 0;
    if (region.readable) prot |= PROT_READ;
    if (region.writable) prot |= PROT_WRITE;
    if (region.executable) prot |= PROT_EXEC;
    return prot;
}

}  // namespace

int PatchCode(void *target, const void *patch, size_t size) {
    if (!target || !patch || size == 0) return -1;

    const uintptr_t start = reinterpret_cast<uintptr_t>(target);
    MemoryRegion region{};
    if (!QueryMemoryRegion(start, region) || !region.executable) {
        LOGE("PatchCode: %p is not in an executable mapping", target);
        return -1;
    }
    if (start + size > region.end) {
        LOGE("PatchCode: %p+%zu crosses into a neighbouring mapping", target, size);
        return -1;
    }

    const size_t page_size = PageSize();
    const uintptr_t page_start = start & ~(page_size - 1);
    const uintptr_t page_end = (start + size + page_size - 1) & ~(page_size - 1);
    const size_t total = page_end - page_start;
    const int original = ProtectionOf(region);

    // Keep the pages executable while write is added: other threads may be
    // running code from them at this very moment.
    if (mprotect(reinterpret_cast<void *>(page_start), total, original | PROT_WRITE) != 0) {
        LOGE("PatchCode: mprotect RWX failed for %p+%zu", target, size);
        return -1;
    }

    memcpy(target, patch, size);

    if (!(original & PROT_WRITE) &&
        mprotect(reinterpret_cast<void *>(page_start), total, original) != 0) {
        LOGE("PatchCode: mprotect restore failed for %p+%zu", target, size);
    }

    __builtin___clear_cache(reinterpret_cast<char *>(target),
                            reinterpret_cast<char *>(target) + size);
    return 0;
}
