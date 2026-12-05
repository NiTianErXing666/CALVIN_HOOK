#include <stdint.h>
#include <stdbool.h>
// 128-bit machine values: vector registers and wide arithmetic.
typedef unsigned __int128 uint128_t;
typedef __int128 int128_t;
uint64_t sub_12c2c(); // 0x12c2c
#include <stddef.h>
#include <sys/types.h>
long sys_mmap(void*, size_t, int, int, int, off_t); // syscall 222, returns void* or -errno
long sys_munmap(void*, size_t); // syscall 215, returns int or -errno

uint64_t sub_10000(uint64_t* arg1, uint32_t arg2) {
  uint64_t var_860; // sp-2144
  uint64_t t0, t3, t4, t5, t7, t10, t11, t15, t17, t20, t23, t25;
  uint64_t t29, t30, _cse0, _cse1;
  uint64_t* t1, t2;
  uint32_t* t6, t9;
  int64_t t8;
  uint32_t t12, t16, t18, t21, t22, t24, _cse2, _cse4, _cse5, _cse3;
  uint8_t t19, t26, t27, t28;
  void* t13;
  void* t14;
  int32_t t31;
  int32_t t32;

  // b0 @0x10000
  // b1 @0x1000c
  _cse0 = (((uint64_t)((arg2 & 0xfff))) << 0x4);
  t11 = (*(uint64_t*)((_cse0 + 0x135f8)));
  t12 = (*(uint32_t*)((_cse0 + 0x13600)));
  // b2 @0x1002c
  // b3 @0x10040
  /* syscall mmap (222) */
  t13 = sys_mmap((void*)0x0, (size_t)((uint64_t)(((((t12 < 0x10000) ? t12 : 0x10000) + 0xfff) & 0x3f000))), (int)0x3, (int)0x22, (int)0xffffffffffffffff, (off_t)0x0);
  // b4 @0x100a8
  // b5 @0x100b4
  t0 = (((t12 < 0x10000) ? t12 : 0x10000) >> 0x3);
  t1 = t13;
  t2 = (t11 + 0x13390);
  do {
    // b6 @0x100cc
    (*t1) = ((*t2) ^ (((uint64_t)((arg2 >> 0x18))) * 0x101010101010101));
    if ((t0 != 0x1)) {
      t0 = (t0 - 0x1);
      t1 = ((uint64_t)(t1) + 0x8);
      t2 = ((uint64_t)(t2) + 0x8);
    }
  } while ((t0 != 0x1));
  // b7 @0x100e0
  // b8 @0x100e8
  t3 = (((t12 < 0x10000) ? t12 : 0x10000) & 0x1fff8);
  /* indexed transform loop: dst[i] = src[i] ^ key; i = ?, step +1, element size 1 */
  do {
    // b9 @0x100f8
    (*(uint8_t*)(((uint64_t)(t13) + t3))) = (uint8_t)((*(uint8_t*)(((t11 + 0x13390) + t3))) ^ ((uint8_t)((arg2 >> 0x18))));
    if (((t3 + 0x1) < ((uint64_t)(((t12 < 0x10000) ? t12 : 0x10000))))) {
      t3 = (t3 + 0x1);
    }
  } while (((t3 + 0x1) < ((uint64_t)(((t12 < 0x10000) ? t12 : 0x10000)))));
  // b10 @0x10110
  /* syscall mmap (222) */
  t14 = sys_mmap((void*)0x0, (size_t)0x5000, (int)0x3, (int)0x22, (int)0xffffffffffffffff, (off_t)0x0);
  // b11 @0x10134
  t4 = 0x0;
  do {
    // b12 @0x1013c
    _cse1 = ((uint64_t)(t14) + t4);
    (*(uint64_t*)(_cse1)) = 0x0;
    (*(uint64_t*)((_cse1 + 0x8))) = 0x0;
    if (((t4 + 0x10) != 0x100)) {
      t4 = (t4 + 0x10);
    }
  } while (((t4 + 0x10) != 0x100));
  // b13 @0x10150
  t5 = 0x0;
  do {
    // b14 @0x10154
    (*(uint64_t*)(((uint64_t)(t14) + t5))) = (*(uint64_t*)(((uint64_t)(arg1) + t5)));
    if (((t5 + 0x8) != 0x40)) {
      t5 = (t5 + 0x8);
    }
  } while (((t5 + 0x8) != 0x40));
  // b15 @0x10168
  (*(uint64_t*)(((uint8_t*)(t14) + 0xe8))) = (*(uint64_t*)(((uint8_t*)(arg1) + 0x40)));
  t15 = (*(uint64_t*)(((uint8_t*)(arg1) + 0x48)));
  (*(uint64_t*)(((uint8_t*)(t14) + 0x100))) = 0x0;
  (*(uint64_t*)(((uint8_t*)(t14) + 0xf0))) = t15;
  (*(uint64_t*)(((uint8_t*)(t14) + 0xf8))) = ((uint64_t)(t14) + 0x4a24);
  (*(uint32_t*)(((uint8_t*)(t14) + 0xa20))) = 0xffffffff;
  (*(uint64_t*)(((uint8_t*)(t14) + 0x108))) = t13;
  if ((t12 < 0x10000)) {
    (*(uint32_t*)(((uint8_t*)(t14) + 0x110))) = t12;
  } else {
    (*(uint32_t*)(((uint8_t*)(t14) + 0x110))) = 0x10000;
  }
  (*(uint32_t*)(((uint8_t*)(t14) + 0x218))) = 0x0;
  (*(uint64_t*)(((uint8_t*)(t14) + 0x4a68))) = 0x0;
  (*(uint32_t*)(((uint8_t*)(t14) + 0x4a70))) = 0x0;
  (*(uint128_t*)(((uint8_t*)(t14) + 0x4a78))) = 0x0;
  (*(uint8_t*)(((uint8_t*)(t14) + 0x4a88))) = 0x0;
  // b16 @0x101cc
  _cse2 = ((t12 < 0x10000) ? t12 : 0x10000);
  t16 = (*(uint32_t*)(((uint64_t)(t13) + ((uint64_t)((_cse2 - 0x4))))));
  t17 = (*(uint64_t*)(((uint64_t)(t13) + ((uint64_t)((_cse2 - 0xc))))));
  t18 = (*(uint32_t*)(((uint64_t)(t13) + ((uint64_t)((_cse2 - 0x10))))));
  t19 = (*(uint8_t*)(((uint64_t)(t13) + ((uint64_t)((_cse2 - 0x15))))));
  (*(uint32_t*)(((uint8_t*)(t14) + 0x4a84))) = (*(uint32_t*)(((uint64_t)(t13) + ((uint64_t)((_cse2 - 0x14))))));
  (*(uint8_t*)(((uint8_t*)(t14) + 0x4a88))) = t19;
  // b18 @0x10204
  // b19 @0x10214
  (*(uint64_t*)(((uint8_t*)(t14) + 0x4a68))) = t17;
  (*(uint32_t*)(((uint8_t*)(t14) + 0x4a70))) = t16;
  (*(uint32_t*)(((uint8_t*)(t14) + 0x4a80))) = t18;
  _cse4 = ((t12 < 0x10000) ? t12 : 0x10000);
  _cse5 = ((t18 << 0x3) + 0x15);
  _cse3 = (_cse4 - _cse5);
  (*(uint64_t*)(((uint8_t*)(t14) + 0x4a78))) = ((uint64_t)(t13) + ((uint64_t)(_cse3)));
  (*(uint32_t*)(((uint8_t*)(t14) + 0x110))) = _cse3;
  // b20 @0x10238
  t6 = ((((uint64_t)((((t12 < 0x10000) ? t12 : 0x10000) - ((t18 << 0x3) + 0x15)))) + (uint64_t)(t13)) + 0x8);
  t7 = 0x1;
  while (true) {
    // b21 @0x10244
    t20 = (*(uint64_t*)((((uint64_t)(t13) + ((uint64_t)((((t12 < 0x10000) ? t12 : 0x10000) - ((t18 << 0x3) + 0x15))))) + (t7 << 0x3))));
    // b22 @0x10254
    t8 = t7;
    t9 = t6;
L_0x10260:
    // b23 @0x10260
    t21 = (*(uint32_t*)(((uint64_t)(t9) - 0x8)));
    if ((t21 <= ((uint32_t)(((uint128_t)(t20)))))) {
      t10 = t8;
      goto L_0x10288;
    } else {
      // b24 @0x1026c
      t22 = (*(uint32_t*)(((uint64_t)(t9) - 0x4)));
      (*t9) = t21;
      (*(uint32_t*)(((uint64_t)(t9) + 0x4))) = t22;
      if (((int64_t)(0x1) < t8)) {
        t8 = (t8 - 0x1);
        t9 = ((uint64_t)(t9) - 0x8);
        goto L_0x10260;
      } else {
        // b25 @0x10284
        t10 = 0x0;
L_0x10288:
        // b26 @0x10288
        (*(uint64_t*)((((uint64_t)(t13) + ((uint64_t)((((t12 < 0x10000) ? t12 : 0x10000) - ((t18 << 0x3) + 0x15))))) + (((-((int64_t)(((bool)(t10 >> 0x1f))))) & 0xfffffff800000000) | ((t10 & 0xffffffff) << 0x3))))) = ((uint64_t)(((uint128_t)(t20))));
        if (((t7 + 0x1) != ((uint64_t)(t18)))) {
          t6 = ((uint64_t)(t6) + 0x8);
          t7 = (t7 + 0x1);
          continue;
        } else {
          goto L_0x102c0;
        }
      }
    }
  }
L_0x102c0:
  // b28 @0x102c0
  t23 = sub_12c2c(&var_860, 0x5000, 0x3, 0x22, 0xffffffffffffffff, 0x0);
  // b29 @0x102d4
  (*(uint32_t*)(((uint8_t*)(t14) + 0x104))) = (*(uint32_t*)(((uint8_t*)(t14) + 0x110)));
L_0x102e8:
  // b30 @0x102e8
  t24 = (*(uint32_t*)(((uint8_t*)(t14) + 0x104)));
  // b32 @0x102f4
  (*(uint32_t*)(((uint8_t*)(t14) + 0x104))) = (t24 - 0x1);
  // b33 @0x10308
  t25 = (*(uint64_t*)(((uint8_t*)(t14) + 0x108)));
  t26 = (*(uint8_t*)((t25 + ((uint64_t)((t24 - 0x1))))));
  // b34 @0x10318
  (*(uint32_t*)(((uint8_t*)(t14) + 0x104))) = ((t24 - 0x1) - ((uint32_t)(t26)));
  // b35 @0x10330
  t27 = (*(uint8_t*)(((uint8_t*)(t14) + 0x4a84)));
  t28 = (*(uint8_t*)((t25 + ((uint64_t)(((t24 - 0x1) - ((uint32_t)(t26))))))));
  // b36 @0x10354
  switch ((((uint32_t)(t28)) ^ (((uint32_t)(t27)) ^ ((((t24 - 0x1) - ((uint32_t)(t26))) * 0xb9) & 0xff)))) {
    case 0x0: /* handler @0x10368 */
      // b37 @0x10368
      goto L_0x103a4;
    case 0x1: /* handler @0x10388 */
      // b38 @0x10388
      goto L_0x103a4;
    case 0x2: /* handler @0x10398 */
      // b39 @0x10398
L_0x103a4:
      // b40 @0x103a4
      // b41 @0x103b0
      goto L_0x103b8;
    case 0x3: /* handler @0x103a4 */
      goto L_0x103a4;
  }
L_0x103b8:
  // b42 @0x103b8
  if (((((uint32_t)(t28)) ^ (((uint32_t)(t27)) ^ ((((t24 - 0x1) - ((uint32_t)(t26))) * 0xb9) & 0xff))) != 0xee)) {
    // b43 @0x103c0
    t29 = ((uint64_t (*)(uint64_t))(*(uint64_t*)(((uint64_t)(&var_860) + (((uint64_t)((((uint32_t)(t28)) ^ (((uint32_t)(t27)) ^ ((((t24 - 0x1) - ((uint32_t)(t26))) * 0xb9) & 0xff))))) << 0x3)))))(t14);
    if ((((uint32_t)(t29)) == 0x0)) {
      // b46 @0x103f0
      goto L_0x102e8;
    } else {
      // b44 @0x103d0
      // b45 @0x103d8
      goto L_0x102e8;
    }
  }
  // b47 @0x10400
  t30 = (*(uint64_t*)(((uint64_t)(t14) + ((((uint64_t)((*(uint8_t*)(((t25 + ((uint64_t)(((t24 - 0x1) - ((uint32_t)(t26)))))) + 0x1))))) & 0x1f) << 0x3))));
  /* syscall munmap (215) */
  t31 = sys_munmap((void*)t14, (size_t)0x5000);
  /* syscall munmap (215) */
  t32 = sys_munmap((void*)t13, (size_t)((uint64_t)(((((t12 < 0x10000) ? t12 : 0x10000) + 0xfff) & 0x3f000))));
  return t30;
}
