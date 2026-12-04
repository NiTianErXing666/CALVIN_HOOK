// Value heuristics for the JNI tracer: mapping readability checks and
// printable renderings of register/memory values.

#include "values.h"

#include <ctime>
#include <unistd.h>
#include <sys/uio.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace qtrace {
namespace {

// Half-open address range [begin, end) of one readable mapping.
struct Range {
    uint64_t begin = 0;
    uint64_t end = 0;
};

struct RangeCache {
    bool loaded = false;
    uint64_t refreshed_ms = 0;
    std::vector<Range> ranges;
};

// Per-thread: traced threads call DescribeValue from QBDI callbacks and must
// not race on a shared cache.
RangeCache& Cache() {
    static thread_local RangeCache cache;
    return cache;
}

uint64_t NowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000 + static_cast<uint64_t>(ts.tv_nsec) / 1000000;
}

// Parses /proc/self/maps into a sorted vector of readable ranges. Returns
// false when the file cannot be opened, leaving `ranges` empty.
bool LoadReadableRanges(std::vector<Range>* ranges) {
    ranges->clear();
    std::FILE* fp = std::fopen("/proc/self/maps", "r");
    if (fp == nullptr) {
        return false;
    }
    char line[512];
    while (std::fgets(line, sizeof(line), fp) != nullptr) {
        unsigned long long begin = 0;
        unsigned long long end = 0;
        char perms[8] = {0};
        if (std::sscanf(line, "%llx-%llx %7s", &begin, &end, perms) != 3) {
            continue;
        }
        if (perms[0] != 'r' || end <= begin) {
            continue;
        }
        ranges->push_back(Range{static_cast<uint64_t>(begin),
                                static_cast<uint64_t>(end)});
    }
    std::fclose(fp);
    std::sort(ranges->begin(), ranges->end(),
              [](const Range& a, const Range& b) { return a.begin < b.begin; });
    return true;
}

// Re-reads the mappings, at most once per second. The old cache is kept when
// the file cannot be read.
void RefreshCache() {
    RangeCache& cache = Cache();
    const uint64_t now = NowMs();
    if (cache.loaded && now - cache.refreshed_ms < 1000) return;
    std::vector<Range> fresh;
    if (LoadReadableRanges(&fresh)) {
        cache.ranges.swap(fresh);
    }
    cache.loaded = true;
    cache.refreshed_ms = now;
}

// Largest n <= max_len with [addr, addr+n) inside one cached range. Returns 0
// when addr is not covered by a readable mapping.
size_t LookupPrefix(const std::vector<Range>& ranges, uint64_t addr,
                    size_t max_len) {
    size_t lo = 0;
    size_t hi = ranges.size();
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ranges[mid].begin <= addr) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) {
        return 0;
    }
    const Range& range = ranges[lo - 1];
    if (addr >= range.end) {
        return 0;
    }
    uint64_t avail = range.end - addr;
    return avail < max_len ? static_cast<size_t>(avail) : max_len;
}

// Readable prefix starting at addr, capped at max_len. The cache is refreshed
// on a miss, at most once per call.
size_t ReadablePrefix(uint64_t addr, size_t max_len) {
    if (max_len == 0) {
        return 0;
    }
    RangeCache& cache = Cache();
    if (!cache.loaded) {
        RefreshCache();
    }
    size_t prefix = LookupPrefix(cache.ranges, addr, max_len);
    if (prefix == 0) {
        RefreshCache();
        prefix = LookupPrefix(cache.ranges, addr, max_len);
    }
    return prefix;
}

constexpr size_t kStringWindow = 64;


bool IsPrintableStringByte(unsigned char c) {
    return (c >= 0x20 && c <= 0x7e) || c == '\t' || c == '\r' || c == '\n';
}

bool IsPrintableFourCcByte(unsigned char c) {
    return c >= 0x20 && c <= 0x7e;
}

// Writes 'ABCD' (single quotes, escaping ' and \\) for four bytes. Returns
// false when the result does not fit into `cap`.
bool FormatFourCc(const unsigned char bytes[4], char* out, size_t cap) {
    char tmp[2 + 4 * 2 + 1];
    size_t n = 0;
    tmp[n++] = '\'';
    for (int i = 0; i < 4; ++i) {
        unsigned char c = bytes[i];
        if (c == '\'' || c == '\\') {
            tmp[n++] = '\\';
        }
        tmp[n++] = static_cast<char>(c);
    }
    tmp[n++] = '\'';
    if (n + 1 > cap) {
        return false;
    }
    std::memcpy(out, tmp, n);
    out[n] = '\0';
    return true;
}

}  // namespace

ssize_t SafeReadMemory(uint64_t addr, void* out, size_t len) {
    if (len == 0) return 0;
    if (addr + len < addr) return -1;
    struct iovec local;
    local.iov_base = out;
    local.iov_len = len;
    struct iovec remote;
    remote.iov_base = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
    remote.iov_len = len;
    const ssize_t got = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    return got;
}

bool IsReadable(uint64_t addr, size_t len) {
    if (len == 0) {
        return false;
    }
    const uint64_t end = addr + static_cast<uint64_t>(len);
    if (end < addr) {
        return false;  // [addr, addr+len) wraps around the address space
    }
    return ReadablePrefix(addr, len) >= len;
}

bool DescribePointerString(uint64_t value, char* out, size_t cap) {
    if (out == nullptr || cap == 0) {
        return false;
    }
    // Fault-free read: unmapped pages are reported by the kernel instead of
    // raising SIGSEGV inside a QBDI callback (where a signal would abort the
    // traced process).
    unsigned char bytes[kStringWindow];
    ssize_t got = SafeReadMemory(value, bytes, sizeof(bytes));
    if (got < 0) {
        // Fallback for kernels/policies without self process_vm_readv: bound
        // the read with the mapping cache.
        const size_t avail = ReadablePrefix(value, kStringWindow);
        if (avail == 0) return false;
        std::memcpy(bytes, reinterpret_cast<const void*>(static_cast<uintptr_t>(value)), avail);
        got = static_cast<ssize_t>(avail);
    }
    if (got <= 0) return false;
    const size_t avail = static_cast<size_t>(got);

    // Worst case escaping: every byte becomes \xNN.
    char tmp[2 + kStringWindow * 4 + 1];
    size_t n = 0;
    size_t visible = 0;
    bool terminated = false;

    tmp[n++] = '"';
    for (size_t i = 0; i < avail; ++i) {
        unsigned char c = bytes[i];
        if (c == '\0') {
            terminated = true;
            break;
        }
        if (!IsPrintableStringByte(c)) {
            return false;
        }
        ++visible;
        if (c == '"' || c == '\\') {
            tmp[n++] = '\\';
            tmp[n++] = static_cast<char>(c);
        } else if (c < 0x20) {
            static const char kHex[] = "0123456789abcdef";
            tmp[n++] = '\\';
            tmp[n++] = 'x';
            tmp[n++] = kHex[c >> 4];
            tmp[n++] = kHex[c & 0x0f];
        } else {
            tmp[n++] = static_cast<char>(c);
        }
    }
    if (!terminated || visible < 3) {
        return false;
    }
    tmp[n++] = '"';
    if (n + 1 > cap) {
        return false;
    }
    std::memcpy(out, tmp, n);
    out[n] = '\0';
    return true;
}

bool DescribeFourCc(uint64_t value, char* out, size_t cap) {
    if (out == nullptr || cap == 0) {
        return false;
    }
    uint32_t v = static_cast<uint32_t>(value);
    unsigned char le[4] = {static_cast<unsigned char>(v & 0xff),
                           static_cast<unsigned char>((v >> 8) & 0xff),
                           static_cast<unsigned char>((v >> 16) & 0xff),
                           static_cast<unsigned char>((v >> 24) & 0xff)};
    if (IsPrintableFourCcByte(le[0]) && IsPrintableFourCcByte(le[1]) &&
        IsPrintableFourCcByte(le[2]) && IsPrintableFourCcByte(le[3])) {
        return FormatFourCc(le, out, cap);
    }
    unsigned char be[4] = {le[3], le[2], le[1], le[0]};
    if (IsPrintableFourCcByte(be[0]) && IsPrintableFourCcByte(be[1]) &&
        IsPrintableFourCcByte(be[2]) && IsPrintableFourCcByte(be[3])) {
        return FormatFourCc(be, out, cap);
    }
    return false;
}

bool DescribeValue(uint64_t value, char* out, size_t cap) {
    // Only user-space looking values are ever dereferenced.
    if (value >= 0x10000 && DescribePointerString(value, out, cap)) {
        return true;
    }
    return DescribeFourCc(value, out, cap);
}

}  // namespace qtrace
