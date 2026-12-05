#include <stdint.h>
#include <stdbool.h>
// 128-bit machine values: vector registers and wide arithmetic.
typedef unsigned __int128 uint128_t;
typedef __int128 int128_t;
struct FILE;

typedef struct FILE FILE;

FILE* fopen(int8_t* path, int8_t* mode); // 0x930
size_t fread(void* ptr, size_t size, size_t n, FILE* stream); // 0x940
int32_t fclose(FILE* stream); // 0x950
int8_t* strstr(int8_t* dst, int8_t* src); // 0x960
int32_t atoi(int8_t* s); // 0x970
int32_t snprintf(int8_t* buf, size_t size, int8_t* format, ...); // 0x980

uint64_t Java_com_qtrace_demo_Detect_nativeCheckEnv(uint64_t* arg1) {
  uint64_t var_2040; // sp-8256
  uint64_t var_2440; // sp-9280
  uint64_t var_2540; // sp-9536
  uint64_t t10, t11;
  FILE* t0;
  size_t t1;
  int32_t t2;
  FILE* t3;
  size_t t4;
  int32_t t5;
  int8_t* t6;
  int8_t* t7;
  int8_t* t8;
  int32_t t9;

  // b0 @0x780
  t0 = fopen("/proc/self/maps", "r");
  // b1 @0x7b8
  t1 = fread(&var_2040, 0x1, 0x1fff, t0);
  t2 = fclose(t0);
  (*(uint8_t*)(((uint64_t)(&var_2040) + t1))) = 0x0;
  // b2 @0x7ec
  t3 = fopen("/proc/self/status", "r");
  // b3 @0x804
  t4 = fread(&var_2440, 0x1, 0x3ff, t3);
  t5 = fclose(t3);
  (*(uint8_t*)(((uint64_t)(&var_2440) + t4))) = 0x0;
  // b4 @0x838
  t6 = strstr(&var_2040, "magisk");
  t7 = strstr(&var_2040, "frida");
  t8 = strstr(&var_2440, "TracerPid:");
  // b5 @0x874
  t9 = atoi(((uint8_t*)(t8) + 0xa));
  // b6 @0x888
  t10 = snprintf(&var_2540, 0x100, "magisk=%d frida=%d tracer=%d", ((uint64_t)(((uint64_t)(t6) != 0x0))), ((uint64_t)(((uint64_t)(t7) != 0x0))), ((uint64_t)(((uint32_t)(t9)))));
  t11 = ((uint64_t (*)(uint64_t, uint64_t))(*(uint64_t*)(((*arg1) + 0x538))))(arg1, &var_2540);
  return t11;
}
