// Host unit test for the qtrace value heuristics.
// Plain asserts and printf, no framework, no dependencies.
//
// Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -I device device/values.cpp unit/test_values.cpp -o /tmp/test_values

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "values.h"

#include <cstdlib>

using namespace qtrace;

namespace {

uint64_t Addr(const void* p) {
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p));
}

void TestIsReadable() {
    char buf[128] = {0};
    // A stack buffer is inside one readable mapping.
    assert(IsReadable(Addr(buf), sizeof(buf)));
    assert(IsReadable(Addr(buf), 1));
    assert(IsReadable(Addr(buf) + 64, 64));

    // Unmapped / wrap-around cases.
    assert(!IsReadable(0x1ULL, 1));
    assert(!IsReadable(0xdead0000ULL, 1));
    assert(!IsReadable(UINT64_MAX, 1));
    assert(!IsReadable(Addr(buf), static_cast<size_t>(-1)));

    std::printf("PASS IsReadable\n");
}

void TestDescribePointerString() {
    char out[80];

    char hello[] = "hello";
    assert(DescribePointerString(Addr(hello), out, sizeof(out)));
    assert(std::strcmp(out, "\"hello\"") == 0);

    // A control byte in the middle disqualifies the string.
    char with_control[] = {'h', 'e', 0x01, 'l', 'l', 'o', '\0'};
    assert(!DescribePointerString(Addr(with_control), out, sizeof(out)));

    // Shorter than three visible characters.
    char too_short[] = "ab";
    assert(!DescribePointerString(Addr(too_short), out, sizeof(out)));

    // No NUL inside the 64-byte window.
    char unterminated[64];
    std::memset(unterminated, 'a', sizeof(unterminated));
    assert(!DescribePointerString(Addr(unterminated), out, sizeof(out)));

    // Quotes and backslashes are escaped.
    char quoted[] = "a\"b\\c";
    assert(DescribePointerString(Addr(quoted), out, sizeof(out)));
    assert(std::strcmp(out, "\"a\\\"b\\\\c\"") == 0);

    std::printf("PASS DescribePointerString\n");
}

void TestDescribeFourCc() {
    char out[80];

    // Little-endian: 41 42 43 44 -> "ABCD".
    assert(DescribeFourCc(0x44434241ULL, out, sizeof(out)));
    assert(std::strcmp(out, "'ABCD'") == 0);

    // Big-endian fallback: 44 43 42 41 -> "DCBA".
    assert(DescribeFourCc(0x41424344ULL, out, sizeof(out)));
    assert(std::strcmp(out, "'DCBA'") == 0);

    // Control bytes in either order.
    assert(!DescribeFourCc(0x00010203ULL, out, sizeof(out)));
    assert(!DescribeFourCc(0x0ULL, out, sizeof(out)));

    // Bits above the low 32 are ignored.
    assert(DescribeFourCc(0xffffffff44434241ULL, out, sizeof(out)));
    assert(std::strcmp(out, "'ABCD'") == 0);

    std::printf("PASS DescribeFourCc\n");
}

void TestDescribeValue() {
    char out[80];

    // Pointer-string branch.
    char hello[] = "hello";
    assert(DescribeValue(Addr(hello), out, sizeof(out)));
    assert(std::strstr(out, "hello") != nullptr);

    // FourCC branch.
    assert(DescribeValue(0x44434241ULL, out, sizeof(out)));
    assert(std::strcmp(out, "'ABCD'") == 0);

    // Neither branch.
    assert(!DescribeValue(0x00010203ULL, out, sizeof(out)));
    assert(!DescribeValue(0x1ULL, out, sizeof(out)));

    std::printf("PASS DescribeValue\n");
}

}  // namespace

static void TestSafeRead() {
    char buf[16] = "hello";
    // A readable buffer: the full range comes back.
    if (SafeReadMemory(reinterpret_cast<uint64_t>(buf), buf, 5) != 5) {
        std::printf("FAIL SafeReadMemory(valid)\n");
        std::exit(1);
    }
    std::printf("PASS SafeReadMemory(valid)\n");
    // An unmapped page must fail cleanly, not crash.
    char tmp[8];
    const ssize_t n = SafeReadMemory(0xdead0000ull, tmp, sizeof(tmp));
    if (n >= 0) {
        std::printf("FAIL SafeReadMemory(unmapped) returned %zd\n", n);
        std::exit(1);
    }
    std::printf("PASS SafeReadMemory(unmapped)\n");
}

int main() {
    TestIsReadable();
    TestDescribePointerString();
    TestDescribeFourCc();
    TestDescribeValue();
    TestSafeRead();
    std::printf("ALL TESTS PASSED\n");
    return 0;
}
