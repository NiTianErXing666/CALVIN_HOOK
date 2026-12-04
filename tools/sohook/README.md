# sohook — 离线静态 inline hook

把 inline hook 直接 patch 进目标 `.so`：产物还是单个 `.so`，加载时函数已经是被 hook 的状态。不需要注入器、伴生库，目标进程里不跑任何安装代码。

## 用法

```bash
bash tools/sohook/build.sh

sohook patch in.so -o out.so \
    --symbol target_add --handler target_add_hook --source handler.c

sohook patch in.so -o out.so \
    --symbol a --handler a_hook --source h.c \
    --symbol b --return 99 \
    --symbol c --passthrough

sohook verify out.so -v
sohook info out.so
```

每个 `--symbol` / `--vaddr` 开一个新 hook，后面跟模式：`--handler`（调用 handler）、`--return`（返回常量）、`--passthrough`（装上但不启用）。`--force-tier 1|2|3` 可指定入口补丁方式，`--dry-run` 只打印布局。

## 原理

- 文件末尾追加 R‑X / R‑W 两个 `PT_LOAD`，程序头表搬进新段并补 `PT_PHDR`。
- 目标入口改成跳 slot gate，slot 存 `dest - gate` 的链接期差值，与加载基址无关（ASLR 下不用重定位）。
- 被覆盖的原指令搬进 trampoline（静态 PIC 重定位）。
- 入口补丁三档自动选择：±128 MiB 内一条 `B`；否则用可执行段尾部零填充里 12 字节的 relay；再不行入口写 3 条 `ADRP/ADD/BR`。
- handler 由 NDK clang 按 freestanding PIC 编译，按最终地址链接进同一个 `.so`。
- RW 段开头的 `SoHookRegistry` 记录每个 hook，`verify`/`info` 读它。

## handler

```c
#include "sohook.h"

int target_add_hook(int a, int b) {
    int r = SOHOOK_ORIGINAL(target_add, int (*)(int, int))(a, b);  // 原函数
    SOHOOK_LOG("target_add(%d, %d) -> %d", a, b, r);                // logcat tag "sohook"
    return r + 1;
}
```

- `SOHOOK_ORIGINAL(name, type)`：调原函数（trampoline）。
- `SOHOOK_LOG(fmt, ...)`：`%d %u %x %p %s %ld %lld %%`，兜底写 fd 2。
- `sohook_resolve(module, symbol)`：按 soname 惰性解析已加载模块的符号。
- `sohook_base()`：本模块 load bias。
- C++ 源码可用，handler 函数要 `extern "C"`。
- 不能有 GOT、动态重定位、静态构造函数、TLS；需要初始化就惰性做（构建时直接报错）。

## 测试

```bash
bash tools/sohook/test/run-matrix.sh [serial]   # Pixel 5 实机矩阵
```

覆盖：C + C++ 两个 handler blob、多 hook（共享 blob + return + passthrough）、tier 2/3、`BL`/`B` 裸函数。

## 限制

- 只处理 ELF64 / AArch64 / `ET_DYN`；输入不能已经 patch 过（没有 `--append`）。
- tier 3 要求目标函数 ≥ 12 字节，且没有外部引用落入后 8 字节。
- 代码段超过 ±128 MiB 时只能靠 tier 2/3。
- `sohook_resolve` 不支持从 APK 直接映射的模块。
