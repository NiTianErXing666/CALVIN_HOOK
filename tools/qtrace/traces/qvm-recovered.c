#include <stdint.h>
#include <stdbool.h>
// 128-bit machine values: vector registers and wide arithmetic.
typedef unsigned __int128 uint128_t;
typedef __int128 int128_t;
uint64_t vm_program(void) {
  // b0 @0x0
  // b1 @0x1
  // b2 @0x2
  // b3 @0x3
  // b4 @0x4
  // b5 @0x5
  // b6 @0x6
  // b7 @0x7
  return 0x3c6ef372fe94f822;
}
