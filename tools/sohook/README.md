# sohook — 离线静态 inline hook

把 inline hook **直接 patch 进目标 `.so` 文件**：产出的还是一个 `.so`，加载时函数就已经是被 hook 的状态。
不需要注入器、不需要伴生库、不需要在目标进程里跑任何安装代码。

```
sohook patch libtarget.so -o libtarget.so \
    --symbol target_add --handler target_add_hook --source handler.c
```

## 原理

在文件末尾追加两段 `PT_LOAD`（R‑X 和 R‑W），把程序头表搬进去并补 `PT_PHDR`，然后把目标函数入口改成跳到一个 **slot gate**：

```
gate:  bti c
       adr  x16, gate            ; x16 = gate 的运行时地址
       adrp x17, slot_page
       ldr  x18, [x17, #slot]    ; slot 里存的是 dest - gate（链接期差值）
       add  x16, x16, x18
       br   x16
```

slot 里的差值与加载基址无关，所以 ASLR 下不用任何运行时重定位。slot 默认指向 handler；`--passthrough` 时指向 trampoline（原函数）。

被覆盖的原指令搬进 **trampoline**（静态 PIC 重定位：B/BL、条件分支、CBZ/TBZ、ADR/ADRP、LDR literal，段内跳转目标重映射），handler 通过 `sohook_orig_<目标>` 调用它。

### 入口补丁三档

| tier | 补丁 | 条件 |
|---|---|---|
| 1 | 1 条 `B gate` | gate 在 ±128 MiB 内（绝大多数 .so） |
| 2 | 1 条 `B cave`，cave 里 12 字节 `ADRP/ADD/BR` 跳 gate | 可执行段末尾的零填充页（段 `p_filesz` 内，或其后同一 4K 页内的 padding，此时把 `p_filesz` 延长到 relay） |
| 3 | 入口处 3 条 `ADRP x16/ADD x16/BR x16` | 没有外部引用落入被覆盖的 12 字节 |

自动选择；`--force-tier` 可指定。多个 hook 各自一个 gate/slot/trampoline；tier 2 的 cave 互不重叠。

### 注册表

RW 段开头是 `SoHookRegistry { "SOHOOK01", version, count, ready, flags, entries[] }`，每条 88 字节：
`target, gate, tramp, handler, slot, patch_insns, tier, relay_vaddr, name[32]`。`sohook verify/info` 读它。

## 构建

```bash
bash tools/sohook/build.sh        # 主机 patcher + ARM64 测试库/probe（NDK r29）
```

## 用法

```
sohook patch <in.so> -o <out.so> <hook>...     每个 <hook> 以目标开头，后跟模式；可重复
  --symbol NAME | --vaddr ADDR[:NAME]          目标（开一个新 hook）
  --handler SYM --source FILE                  调用 handler；原函数经 sohook_orig_<目标>
      [--include DIR]... [--cflag FLAG]...
  --return <void|int>                          返回常量
  --passthrough                                装上但不启用（slot 指向 trampoline）
  --force-tier 1|2|3
  --dry-run  -v  --ndk DIR
sohook verify <file> [-v]
sohook info <file>
```

同一 `--source` + 同一编译参数的 handler 共用一个 blob（一份 runtime、一次编译）；`--symbol` 只需给出本次要 hook 的函数，
源码里没被 hook 的其它 handler 也能编译：它们引用的 `sohook_orig_X` 解析到 `X` 自己的入口（没被 patch 就是原函数）。

## handler 写法

handler 是 freestanding 代码，直接链进目标 .so，没有 libc、没有 GOT、没有构造函数。runtime 只提供三样东西：

```c
#include "sohook.h"

int target_add_hook(int a, int b) {
    int r = SOHOOK_ORIGINAL(target_add, int (*)(int, int))(a, b);  // 原函数（trampoline）
    SOHOOK_LOG("target_add(%d, %d) -> %d", a, b, r);                // logcat tag "sohook"，兜底 fd 2
    void *getpid = sohook_resolve("libc.so", "getpid");             // /proc/self/maps + dynsym 惰性解析
    return r + 1;
}
```

- `SOHOOK_ORIGINAL(name, type)`：调原函数。用 Materialize 过的指针（ADRP+ADD，±4 GiB）而不是直接 `bl`，
  这样 blob 的尺寸不随链接地址变化。**不要**绕过它直接 `bl sohook_orig_*`（会生成 range‑extension thunk，两次链接布局不一致）。
- `SOHOOK_LOG`：`%d %u %x %X %p %s %c %ld %lld %%`；`__android_log_write` 第一次调用时从 liblog.so 解析。
- `sohook_resolve(module, symbol)`：按 soname 找已加载模块，GNU hash 优先、DT_HASH 兜底。
- `sohook_base()`：本模块的 load bias（链接期基址由 patcher 写进 `.data` 的一个 slot，运行时相减得到）。
- C++ 源码同样支持（`--source x.cpp`），handler 函数要 `extern "C"`。

硬性限制（构建时会报错而不是静默出错）：不能有 GOT / 动态重定位 / 静态构造函数 / TLS / `.eh_frame`。
需要初始化就做成惰性初始化。

## 校验与测试

```bash
sohook verify out.so -v          # ELF 结构、PT_LOAD 不重叠、注册表、入口 B 的落点、slot 指向、relay
bash tools/sohook/test/run-matrix.sh [serial]   # Pixel 5 实机矩阵
```

`test/run-matrix.sh` 覆盖：C + C++ 两个 blob；四个 hook（共享 blob 的两个 handler + return + passthrough）；
`libtarget_pad.so`（`-z separate-code`）上的 tier 2 ×2 + tier 3；`BL`/`B` 裸函数的 passthrough 与强制 tier 3。

调试：`SOHOOK_KEEP_WORK=1` 保留 `/tmp/sohook-work-*`（含 `blob.g<N>.pass1.elf`）。

## 已知限制

- 只处理 ELF64 / AArch64 / `ET_DYN`；输入不能已经 patch 过（没有 `--append`）。
- tier 3 需要目标函数 ≥ 12 字节且没有外部引用落入后 8 字节。
- 目标 .so 的代码段若超过 ±128 MiB（gate 够不着）只能走 tier 2/3。
- 没有构造期回调：handler 里的全局状态必须惰性初始化。
- 只 hook .so 里的函数符号（导出或 symtab 里可见）；被 strip 掉的本地函数用 `--vaddr`。
- `sohook_resolve` 不支持从 APK 直接映射的模块（maps 里是 `base.apk!/lib/...`，读不到符号表）。
