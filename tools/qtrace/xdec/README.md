# qtrace × xdec — trace IR 与 VMP 反虚拟化

qtrace 记录**实际执行**的指令、寄存器变化、内存读写值与调用参数；[xdec](../../../xdec)
把这些 PC 提升成带类型的 SSA IL，并提供反虚拟化（VMP）流水线。本目录是两者的桥：

```
设备（libqtrace.so）                 主机
┌──────────────────────┐   QTRB   ┌────────────────────────────────────────────┐
│ inline hook 目标函数  │ ───────► │ qtrace export   → xdec tracedb v6 engine   │
│ QBDI 逐指令执行       │          │                   （xdec decompile --engine）│
│ regs / mem / call /   │          │ qtrace_ir.py    → trace.ir.json            │
│ ret / jstring        │          │                   （xdec IL + 数据流注解）  │
└──────────────────────┘          │ vmp_handlers.py → handlers.json            │
                                   │                   （dispatcher / handler / │
                                   │                     bytecode / 执行序列）  │
                                   │ lift_qvm.py     → C + IL 解释器位精确校验   │
                                   └────────────────────────────────────────────┘
```

## 前置

xdec 已随仓库 vendored 在 `tools/xdec/`（上游 commit 与本地补丁见
`tools/xdec/UPSTREAM.md`），构建一次即可：

```bash
bash tools/xdec/build.sh                  # -> tools/xdec/build/bin/{xdec,pyxdec}
export XDEC_BIN=$PWD/tools/xdec/build/bin/xdec   # 可选，脚本默认就用这个路径
```

需要 CMake ≥ 3.22、Ninja、C++20 编译器和 pybind11（`pip install pybind11`）。

## 1. tracedb：让 xdec 反编译“实际走过的路径”

```bash
qtrace export trace.bin -o engine/ [--image-base 0x...]
xdec decompile libfoo.so 0x780 --engine engine/ -o traced.c
```

`qtrace export` 生成 xdec 的 tracedb v6 引擎目录：

```
engine/manifest.json
engine/dicts/mnemonic.dict
engine/threads/thr_%08d/segments/seg_00000000/{trace.row,callgraph.row,flow.row}
```

映射规则：

- **trace.row**：每条执行过的指令一行，PC 换成模块内偏移；`globalEventId` 即
  trace 内的顺序号。QTRB v2 的 META 带 `module_base / tramp / target_off / patch`，
  不需要靠符号名猜基址。
- **hook trampoline**：被 hook 函数的第一条指令在 trampoline 里执行。导出时把
  `tramp + 4*k (k < patch)` 的行映射回 `target_off + 4*k`，并丢掉 trampoline
  末尾“跳回函数体”的合成分支——这样 coverage 与磁盘上的 `.so` 对齐。
- **callgraph.row**：每个 End 记录切出一次调用；`calleeTarget = image_base + target_off`，
  `flags` bit0=indirect（用 calleeTarget 做锚点）、bit3=no-return。
- **flow.row**：只对分支指令写，写入**实际去向**（包括条件分支的落空方向
  `target = pc+4`）。xdec 在 trace 模式下用 observed successors 重建 CFG，
  落空边缺失会让后续基本块变成空块（实测踩过）。
- 多线程 trace 文件各自成为一个 thread；xdec 会合并匹配的 invocation。

结果：`xdec decompile --engine` 只提升执行过的路径，未执行的分支留空，VMP 的
dispatcher 间接跳转由 trace 直接解析。

## 2. trace.ir.json：汇编抽象化 IR + 数据流

```bash
python3 qtrace_ir.py trace.bin --image libfoo.so --entry 0x780 -o trace.ir.json
```

对同一份 trace：

- 先跑 `xdec observe lib 0x780 --to ssa --engine engine/ --out dump/`
  （本工具会自动跑；`--il dump/` 可复用），拿到 `00-lifted.il` / `11-ssa-post-stack.il`；
- 按模块偏移把每条执行指令与 IL 对齐，输出：

```json
{"pc": 1976, "asm": "bl #0x180", "block": "b1",
 "il": ["write x30, const:i64(0x7b4)", "%16 = call:i64 const:i64(0x930)"],
 "ssa": ["%16 = call:i64 const:i64(0x930)(...)"],
 "regs": {"x0": [0, 540...], "x30": [0, 1972]},
 "mem": [{"op": "r", "addr": 540..., "size": 8, "value": ...}],
 "call": {"target": 531..., "sym": "libfoo.so+0x930 plt+0x0",
          "args": [...], "strings": {"0": "\"/proc/self/maps\""}},
 "taken_to": 2352, "flow": "call"}
```

`stats.coverage` 给出执行 PC 占静态提升指令的比例，可在 `lifted_blocks` 里看到
未执行块的完整 IL。数据流是“观察值”而非符号推断：寄存器 before/after、内存
地址/宽度/值、调用实参和字符串都来自 QTRB。

## 3. VMP：从 trace 恢复虚拟 ISA

```bash
python3 vmp_handlers.py trace.ir.json -o handlers.json
python3 lift_qvm.py --handlers handlers.json --ir trace.ir.json -o vm.c
```

`vmp_handlers.py`：

- **dispatcher**：以 `br/braa/brab/brx` 结尾的块。直接线程化 VM 每个 handler
  尾部都有一份 dispatch，比较链/跳表 VM 也能识别；
- **handler entry**：dispatcher 的实测后继块；每个 invocation 里按执行顺序记录
  `execution_sequences`；
- **handler 摘要**：执行的 pc 集合、写过的寄存器、内存读写的宽度/值、调用；
- **observed_code**：所有 1 字节读里最长的一段连续地址——解释器取指读出的
  字节码本体（含操作数）。

`lift_qvm.py` 演示最后一步（针对 `test/qvm.c` 的直接线程化 VM）：

1. 用 `execution_sequences[0][i]` 与 bytecode 第 i 步对齐，**从 trace 本身推出
   opcode → handler 映射**；
2. 依据 handler 的观察特征分类语义（`ret`→halt、`str x0,[x2…]`→st、
   `ldr x0,[x2…]`→ld、`add x0,x12,x0`→add、`mul/eor`→xor、`ldrb w0`→mov），
   可用 `--map '{"0x4df0": ["mov","imm"]}'` 覆盖；
3. 用 `xdec.il.FunctionBuilder`（`Arch::Custom64`、acc + r0..r7 虚拟寄存器）
   逐条生成 IL；`xdec.decompile_from_il` 输出 C；
4. 再用 `xdec.il.Interpreter` 执行提升后的 IL，与 trace 记录的原始返回值
   **位精确比对**。

实测（`test/qvm.c`，8 条虚拟指令）：

```
bytecode: 15 bytes, 8 virtual instructions
[00] mov 5   [01] st r0   [02] mov 3   [03] add r0
[04] xor 2   [05] st r1   [06] ld r1   [07] halt
wrote vm.c
IL interpreter: 0x3c6ef372fe94f822  native trace: 0x3c6ef372fe94f822  MATCH
```

xdec 把整段字节码常量折叠成 `return 0x3c6ef372fe94f822;`，说明提升、SSA、
MBA/常量传播全部生效。

## 4. 真实 VMP 的扩展点

- **dispatcher 形态**：switch 跳表（`ldr xN, [table, op, lsl #3]; br xN`）、
  比较链（handler entry 是条件分支目标）、嵌套/多级 VM。识别规则集中在
  `find_dispatchers` / `segment_handlers`，按样本扩规则，不改核心。
- **handler 语义**：分类器只是起点。真实样本建议：先用 `trace.ir.json` 的
  每个 handler 的 IL + 内存偏移聚合出“读 `ctx+8*rs`、写 `ctx+8*rd`”的效果摘要，
  再把确认后的映射写进 `--map`；RQT 那类 47 opcode 的 VM 也是几十条规则的事。
- **操作数编码**：`observed_code` 只恢复被读到的字节；寄存器差分编码、PC 相关
  XOR、滚动 key 需要在 `decode()` 前加一层解码器（数据来自 trace 的地址/值）。
- **多轮/多输入**：一次 trace 只覆盖一条路径。用不同输入抓多份 trace，
  `export` 支持多个文件合并成一个 engine，`qtrace_ir`/`vmp_handlers` 天然按
  invocation 聚合，可补齐 handler 覆盖。
- **去混淆**：字节码提升成 `il::Function` 后，xdec 的 OLLVM 恢复、MBA 化简、
  结构化与类型恢复直接可用；不需要为每个保护器改 xdec 核心。

## 5. 真实 VMP 加固实测

用两个 GitHub 上现成的 VMP 工具加固 `test/` 里的函数，再跑同一条 trace→xdec 流水线。

### VMPacker（ARM64 ELF VMP，Go 实现）

```bash
# 编译 stub（NDK clang）与 packer，见 VMPacker 的 Makefile；然后：
vmpacker -func vmp_hash -v -o libvmp_target_packed.so libvmp_target_base.so
# 22 条 ARM64 指令 -> 505 B 自定义字节码 + 注入解释器 + token 入口，符号被 strip
```

| | 基线 | VMPacker 加固 |
|---|---|---|
| 原生执行指令 | 124 | **38,127**（307×） |
| xdec 反编译 `vmp_hash` | 完整 FNV 循环 | token 包装器：`sub_10000(&args, 0xa5000000, ...)` |
| 反编译解释器（trace 到 `0x10000`） | — | 215 行 C：描述符表、mmap、字节码 XOR 解密、逆向 PC 解码、handler 表 |
| handler 恢复 | — | 1 个 `blr` dispatcher → **18 个 handler 函数**（另有 4 个 switch 块） |

xdec 还原出的解释器核心（`traces/vmpacker-interp.c`）：

```c
key = token >> 24;                              // 0xa5，来自入口 x16
dst[i] = src[i] ^ key;                          // 字节码落盘前解密
...
pc = vm->pc; len = code[--pc]; pc -= len;       // 字节码倒序
op = code[pc] ^ (vm->key ^ ((pc * 0xb9) & 0xff));   // VMPacker 的 opcode 解码
if (op != 0xee) vm->ret = table[op](vm);        // 函数指针 handler 表
```

handler 函数直接反编译出了 VM 语义，例如
`0x12228`: `stack[++sp] = regs[bytecode[pc+1] & 31]`（PUSH_REG）、
`0x12264`: `regs[bytecode[pc+1] & 31] = stack[sp--]`（POP_REG）。

### amice v0.1.6-beta.2（LLVM Pass 级指令虚拟化）

```bash
source amice/env.sh
AMICE_VM_VIRTUALIZE=true aarch64-linux-android-clang -shared -fPIC -O2     test/amice_target.c -o libamice_target.so
```

| | 基线 | amice 加固 |
|---|---|---|
| 原生执行指令 | 124 | **5,208**（42×） |
| xdec 反编译 `amice_mix` | 乘/异或/循环移位 | 常量 + `sub_20dc(token, &args)` 包装器 |
| 反编译 VM runtime（trace 到 `0x20dc`） | — | 65 KB C，`while (true) { switch (op) { case 0x0..0x10 } }` |
| handler 恢复 | — | 2 个 dispatcher、18 个 handler 块；3,329 个 MBA 表达式 |

amice 的运行时把 VM 状态和 MBA 混淆揉在一起，xdec 仍能恢复解释器主循环和
17 个 case 的 handler 结构（`traces/amice-interp.c`），但常量/算术仍是 MBA 形态，
需要后续用 xdec 的代数化简或人工映射。amice 的 VMP 对"数组/循环 + 静态数据"
形式会跳过（`RUST_LOG=amice=debug` 可见 materialize 失败），纯算术函数可正常虚拟化。

### 为跑通真实 VMP 做的两个修正

- **捕获 x9–x17**：VMPacker 的 token 入口把 token 放在 `x16`，而原来的入口只保存
  `x0–x8`，QBDI 状态注入时 x16=0，VM 直接返回 0。现在 thunk 先把 `x9–x17` 存进
  80 字节栈帧，`EntryCtx` 增加 `x9_17[9]`，VM 注入/回写，trace 恢复正常。
- **`target.offset`**：VMP 产物被 strip 后没有符号；配置 `target.module` +
  `target.offset` 即可 hook 解释器入口（`qtrace run --offset` 也会写进配置）。
- **`blr` dispatcher**：函数指针型 VM 的 handler 是 `blr table[op]`，不是 `br`。
  `vmp_handlers.py` 增加 `call_dispatchers`，把目标变化的间接调用也当作 handler 表，
  并按"直到返回到 callsite+4"切出 handler 体。

**这是"解释器级"恢复**：拿到的是 VM 的解密、派发和 handler 语义，原始 `vmp_hash`
的算法还藏在加密字节码里。要得到原始算法，需要像 `lift_qvm.py` 那样把字节码也
提升成 `il::Function`——先用多组输入 trace 恢复 ISA/操作数编码，再把 handler 语义
映射成虚拟指令；VMPacker/amice 这类商业级 VM 的 ISA 更复杂，是下一步工作。

## 限制

- `qtrace_ir.py` 需要 xdec 能静态提升目标函数（VMP handler 里若有完全不可解析的
  间接跳转，先靠 `--engine` 的 coverage 解析；`observe --engine` 是本仓库对
  xdec 的小扩展，补丁在 `tools/xdec/patches/`）。
- `lift_qvm.py` 是**针对 demo VM 的模板**：虚拟寄存器布局、操作数宽度、语义
  分类都要按目标 VM 调整；`FunctionBuilder`/`decompile_from_il`/`Interpreter`
  的用法是通用的。
- trace 只包含执行过的路径；未执行的 handler 不会出现在 `handlers.json`。
- QTRB v2 起 META 才有模块基址；v1 的 trace 需要重新抓。

## 文件

| 文件 | 作用 |
|---|---|
| `../../host/tracedb_export.cpp` | `qtrace export`：QTRB → xdec tracedb v6 |
| `qtrace_ir.py` | IL + 数据流注解 → `trace.ir.json` |
| `vmp_handlers.py` | dispatcher/handler/bytecode/执行序列 → `handlers.json` |
| `lift_qvm.py` | demo VM：handler 映射 → xdec IL → C + 位精确校验 |
| `../../test/qvm.c` | 直接线程化的小型寄存器 VM（demo 目标） |
