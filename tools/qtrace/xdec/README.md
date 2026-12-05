# qtrace × xdec — trace IR 与 VMP 反虚拟化

qtrace 记录**实际执行**的指令、寄存器变化、内存读写值与调用参数；[xdec](../../xdec)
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

## 0. 一条命令

```bash
python3 pipeline.py trace.bin... --image libfoo.so -o out/
```

依次做四件事，下面各节是它的分步形式：

1. `qtrace export --calls` → `out/engine/`（tracedb）和 `out/engine.calls/`（嵌套 callgraph）；
2. 反编译入口 `out/fn-<entry>.c`，再反编译占执行量大头的模块内被调函数 `out/fn-<offset>.c`；
   入口自己只执行几条、其余都在某个被调函数里时，直接报告“入口是包装器”；
3. `out/trace.ir.json`：在占大头的那个函数处提升 IL（解释器、handler、被调函数一并提升）；
4. `out/handlers.json`：dispatcher / handler / 字节码 / 执行序列。

大 trace 只标注前几次调用（`--max-invocations`，默认 4）；`--no-ir` 只做引擎和反编译。

## 1. tracedb：让 xdec 反编译“实际走过的路径”

```bash
qtrace export trace.bin -o engine/ --image libfoo.so --calls
xdec decompile libfoo.so 0x780 --engine engine/ -o traced.c
xdec decompile libfoo.so 0x10000 --engine engine.calls/ -o interp.c   # 入口调用的模块内函数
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
- **`--calls`**：另写 `engine.calls/`，callgraph 按模块内调用嵌套（`parentCallId`，
  `bl` 帧从调用点行起、`blr` 帧从被调函数第一行起，控制回到 `callsite+4` 时闭合）。
  xdec 用 `calleeTarget` 选覆盖，所以入口调用的每个模块内函数都能按偏移反编译——
  导出函数只是 VMP 包装器时，不必再按 offset 上设备抓第二次。`callees.json` 列出
  各被调函数的调用次数、执行行数、嵌套深度和调用方。不带 `--calls` 时 flat engine 逐字节不变。
- **`--image`**：按 ELF 的 PT_LOAD 范围剔除 `trace.modules` 里其它模块执行的行。

结果：`xdec decompile --engine` 只提升执行过的路径，未执行的分支留空，VMP 的
dispatcher 间接跳转由 trace 直接解析。

## 2. trace.ir.json：汇编抽象化 IR + 数据流

```bash
python3 qtrace_ir.py trace.bin --image libfoo.so -o trace.ir.json
# --entry 默认取 trace META 里的偏移；--also 0x12228,0x12264 再提升 handler 等函数的 IL；
# --max-invocations N 只标注前 N 次调用（热函数的大 trace）。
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

`vmp_handlers.py` 认三种派发形态：

- **`br/braa/brab/brx` 跳表/直接线程化**：以间接跳转结尾的块；`.plt` 里的
  `br x17` thunk 会被识别成 `trampolines[]` 而不是 dispatcher（否则每个 PLT 条目
  都成了"dispatcher"）；
- **比较树**（`state-machine` VM 常见，DroidGuard 就是）：`mov/movk` 组常数 →
  `cmp wKey, wN` → `b.le/b.gt` 的二分子树，叶子 `b.eq/b.ne` 直接分支到 handler。
  判据：join（分支入度 ≥3、纯搬运的块）+ 以它写 key 寄存器者为 root，闭包出整棵树，
  再从镜像静态补齐没执行到的节点/叶子；token 取叶子比较的常数（`movk` 的 `lsl #16`
  也算进去，块粒度下 mov 落在前一块里时按镜像往回找）；
- **`blr` 函数指针表**：目标变化的间接调用也算（`call_dispatchers`）。

其它输出：

- **handler entry**：dispatcher/tree 的后继块；每个 invocation 里按执行顺序记录
  `execution_sequences`（每条带 handler / leaf / token）；
- **handler 摘要**：执行的 pc 集合、写过的寄存器、内存读写的宽度/值、调用；
- **observed_code**：所有 1 字节读里最长的一段连续地址——解释器取指读出的
  字节码本体（含操作数）。

### block 粒度 + 采样

几亿条指令的调用（DroidGuard 的 init 就是 9,000 万条）逐指令 trace 不现实。
设备侧把 `trace.granularity = block`：QBDI 只在**基本块入口**回调，一条记录
=`[pc,end)` + 相对上次记录的寄存器变化；指令从镜像里读。

再配两个采样键，把体积压到"不同块数 + 想要的调度流"：

```
trace.granularity = block
trace.repeat = 48          # 每个块最多记 48 次（0 = 每块都记）
trace.always = 0x14734,0x14740,0x14744,0x14754,...   # 这些块每次都记
```

`trace.always` 一般是比较树的节点/叶/join 和 handler entry：这样**整条调度序列**
完整落盘，而 handler 体只留前 48 次。注意 always 的粒度是"块起点"——树 join 若常被
fallthrough 顺路穿过（没有成为块起点），要把"包含它的块起点"也列上。
`pipeline.py --sample-blocks N` 则控制 **export** 时每个块展开成指令行的次数
（覆盖率与 CFG 只需要每块每边一次）。

块粒度也能带内存访问：`trace.mem = r|w|rw` 时设备写 `mem_pc`（kind=11，
`pc`+`op`+`addr`+`size`+`value`），只登记**被记录的块**里的访问；`qtrace_ir.py`
把它们挂到 `pcs[pc].mem` 上（同一条指令在同一块只执行一次，所以不会膨胀）。

实测（DroidGuard pia_attest init，Pixel 5）：90,470,794 条 guest 指令、
13,641,017 次块进入，trace 197.9 MB，QBDI 跑完约 15 s（3-4 倍实时 ≈ 6M instr/s）。

### DroidGuard（真机，2026-12-05）

`re/dgdev/xdec_init/` 有完整产物。要点：

| | 外层树（`w10`） | 内层树（`w21`） |
|---|---|---|
| 静态规模 | 9 节点 / 8 叶 / 9 entry / 4 token | 482 节点 / 355 叶 / **357 entry / 353 token** |
| init 内调度 | 79,225 | 312,300 |
| ss 内调度 | 406 | 1,320 |

- init 一共 **391,525 次调度**，带 token 的 296,152 次、**259 个不同 token**
  （ss 只有 137 个，125 个与 init 重叠）；触及 **290 个 handler**（内层树 261/357）。
- 另有 10 个 `br xN` 状态机（`0xe63c`、`0x34b40`…）只在 init 里出现。
- `fn-0x138d8.c`（外层 VM）和 `fn-0x1456c.c`（内层 VM）是 xdec 直接从这份 trace
  反编译出来的函数；后者的 slot 类型判定片段见 `re/dgdev/XDEC_VMP_NOTE.md`。

`lift_qvm.py` 演示最后一步（针对 `test/qvm.c` 的直接线程化 VM）：

1. 用 `execution_sequences[0][i]` 与 bytecode 第 i 步对齐，**从 trace 本身推出
   opcode → handler 映射**；
2. 依据 handler 的观察特征分类语义（`ret`→halt、`str x0,[x2…]`→st、
   `ldr x0,[x2…]`→ld、`add x0,x12,x0`→add、`mul/eor`→xor、`ldrb w0`→mov），
   可用 `--map '{"0x4df0": ["mov","imm"]}'`（内联 JSON 或文件）覆盖；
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
| 单遍流程（`pipeline.py`，只 trace 包装器 `vmp_hash`） | — | `vmp_hash` 自身 17 条、`0x10000` 占 100%；从这一份 trace 反编译的解释器与两遍结果**逐字节一致**，18 个 handler 各自反编译成独立函数；`trace.ir.json` 中 38,110/38,127 行带 IL |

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
`0x12228`: `stack[++sp] = regs[bytecode[pc+1] & 31]`（PUSH_REG，执行 175 次）、
`0x12264`: `regs[bytecode[pc+1] & 31] = stack[sp--]`（POP_REG，122 次）。

复现只需 trace 导出函数一次：

```bash
python3 pipeline.py vmp-packed.bin --image libvmp_target_packed.so -o out/
```

### amice v0.1.6-beta.2（LLVM Pass 级指令虚拟化）

```bash
source amice/env.sh
AMICE_VM_VIRTUALIZE=true aarch64-linux-android-clang -shared -fPIC -O2     test/amice_target.c -o libamice_target.so
```

| | 基线 | amice 加固 |
|---|---|---|
| 原生执行指令 | 124 | **5,208**（42×） |
| xdec 反编译 `amice_mix` | 乘/异或/循环移位 | 常量 + `sub_20dc(token, &args)` 包装器 |
| 反编译 VM runtime（`0x20dc`） | — | 65 KB C，`while (true) { switch (op) { case 0x0..0x10 } }` |
| 单遍流程（`pipeline.py`，只 trace 包装器 `amice_mix`） | — | `amice_mix` 自身 31 条、runtime `0x20dc` 占 99.4%，其下的 `0x1f3c/0x1e98/0x2060/0x1fd0` 按深度列出；3,329 个 MBA 表达式仍在 |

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
  现在只在已知想 trace 解释器本身时才需要——trace 导出函数一次，`pipeline.py` 会报出
  解释器偏移并直接反编译（`--calls` 的嵌套 callgraph）。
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
| `pipeline.py` | 一条命令：engine → 反编译入口与被调函数 → IR → handlers |
| `../host/tracedb_export.cpp` | `qtrace export`：QTRB → xdec tracedb v6（`--calls` 嵌套 callgraph） |
| `qtrace_ir.py` | IL + 数据流注解 → `trace.ir.json` |
| `vmp_handlers.py` | dispatcher/handler/bytecode/执行序列 → `handlers.json` |
| `lift_qvm.py` | demo VM：handler 映射 → xdec IL → C + 位精确校验 |
| `../test/qvm.c` | 直接线程化的小型寄存器 VM（demo 目标） |
