#pragma once

#include <cstdint>
#include <vector>

struct MemoryRegion {
    uintptr_t start;
    uintptr_t end;  // one past the last byte
    bool readable;
    bool writable;
    bool executable;
};

// Snapshot of /proc/self/maps, in address order. Returns false if unreadable.
bool ReadMemoryRegions(std::vector<MemoryRegion> &regions);

// The mapping that contains `addr`. Returns false when it is unmapped.
bool QueryMemoryRegion(uintptr_t addr, MemoryRegion &region);
