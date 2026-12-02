#include "memory_map.h"

#include <cstdio>

namespace {

enum class ReadResult { Region, Skipped, End };

// Parses one line: "start-end perms offset dev inode pathname".
ReadResult ReadRegion(FILE *fp, MemoryRegion &region) {
    char line[512];
    if (!fgets(line, sizeof(line), fp)) return ReadResult::End;

    unsigned long start = 0, end = 0;
    char perms[5] = {};
    int name_offset = 0;
    if (sscanf(line, "%lx-%lx %4s %*x %*x:%*x %*u %n", &start, &end, perms, &name_offset) != 3)
        return ReadResult::Skipped;
    if (end <= start) return ReadResult::Skipped;

    region.start = static_cast<uintptr_t>(start);
    region.end = static_cast<uintptr_t>(end);
    region.readable = perms[0] == 'r';
    region.writable = perms[1] == 'w';
    region.executable = perms[2] == 'x';
    const char *name = line + name_offset;
    region.file_backed = name[0] != '\0' && name[0] != '\n';
    return ReadResult::Region;
}

}  // namespace

bool ReadMemoryRegions(std::vector<MemoryRegion> &regions) {
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return false;

    regions.clear();
    while (true) {
        MemoryRegion region{};
        if (ReadRegion(fp, region) == ReadResult::End) break;
        if (region.end > region.start) regions.push_back(region);
    }
    fclose(fp);
    return !regions.empty();
}

bool QueryMemoryRegion(uintptr_t addr, MemoryRegion &region) {
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return false;

    bool found = false;
    while (true) {
        MemoryRegion next{};
        switch (ReadRegion(fp, next)) {
            case ReadResult::End:
                fclose(fp);
                return found;
            case ReadResult::Skipped:
                continue;
            case ReadResult::Region:
                break;
        }
        // lines are in address order, so once we pass `addr` it is unmapped
        if (next.start > addr) break;
        if (addr < next.end) {
            region = next;
            found = true;
            break;
        }
    }
    fclose(fp);
    return found;
}
