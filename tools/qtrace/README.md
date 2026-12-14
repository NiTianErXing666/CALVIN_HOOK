# qtrace — 基于 QBDI 的函数级 trace

用 CALVIN_HOOK 的 inline hook 拦住目标函数（典型是 JNI native），把**每一次调用**交给 QBDI 执行。
默认只记三样：模块+偏移、逐条汇编、变化的寄存器。符号名（`trace.symbols`）、BL/RET 字符串探测
（`trace.strings`）、内存读写（`trace.mem`）、浮点返回（`trace.fp`）都是显式开关，因为每一项都要
额外回调或读内存。JNI 参数/返回值只在配了 `target.sig` 时记录。输出紧凑二进制（默认）、JSONL 或文本。

与 sohook 的区别：sohook 是"加载前就改文件"，qtrace 是"运行期观测"。

## 构建

QBDI 需要先构建（内含 LLVM，一次即可）：

```bash
# 在 QBDI 源码树里
mkdir -p build-android && cd build-android
NDK_PATH=$HOME/Android/Sdk/ndk/29.0.14206865 sh ../cmake/config/config-android-aarch64.sh
ninja

# 然后
cd tools/qtrace
bash build.sh          # libqtrace.so + 测试库/probe + host CLI + 单元测试
```

`QBDI_ROOT` 默认指向 `<workspace>/QBDI`，可用环境变量覆盖。

## 用法

### 设备自测（最快验证）

```bash
adb push .build-device/libqtrace.so /data/local/tmp/
adb push .build-test/libqtarget.so .build-test/qprobe /data/local/tmp/
adb push <config> /data/local/tmp/qtrace.cfg
adb shell "cd /data/local/tmp && ./qprobe /data/local/tmp/libqtarget.so /data/local/tmp/libqtrace.so /data/local/tmp/qtrace.cfg"
```

`qprobe` 自己 dlopen 目标库、启动 tracer、调用各测试函数。轨迹在 `/data/local/tmp/qtrace-<pid>-<tid>.bin`。

### 注入真实 app 并完整复现

以仓库里的 `test/app`（com.qtrace.demo，每秒调一次 native 环境检测）为例：

```bash
# 1. 装 demo（已预编译 .build/qtrace-demo.apk）
adb install -r test/app/.build/qtrace-demo.apk

# 2. 冷启动一个干净进程（旧进程里可能已经加载过同名库）
adb shell "su -c 'am force-stop com.qtrace.demo'"
adb shell am start -n com.qtrace.demo/.MainActivity

# 3. 注入并 hook 目标 JNI 函数
.build-host/qtrace run --device <serial> --package com.qtrace.demo \
    --module libdetect.so \
    --symbol Java_com_qtrace_demo_Detect_nativeCheckEnv \
    --sig "()Ljava/lang/String;"

# 4. 等 1~2 秒（app 每秒调用一次；trace 每 flush_ms 落盘一次），然后取回：
#    每个被 trace 的线程一个文件，pull 逐个取，不会把多个文件拼在一起
.build-host/qtrace pull --device <serial> --package com.qtrace.demo -o .

# 5. 解码（可一次给多个文件）
.build-host/qtrace show qtrace-*.bin          # 人类可读
.build-host/qtrace show qtrace-*.bin --jsonl  # 交给 jq/脚本
```

实测输出（节选）：JNI 参数、`/proc/self/maps` 的 BL 字符串参数、strcmp 的
`x1="magisk"` / `x1="frida"` / `x1="TracerPid:"`、`NewStringUTF` 的栈上字符串、
`jniret "magisk=0 frida=0 tracer=0"`、9288 条指令的逐条汇编/寄存器/内存读写、
`end reason=return ret=...`。整个过程不需要 debuggable，也不需要 `setenforce 0`。

### 注入真实 app

```bash
.build-host/qtrace run --device <serial> --package com.example.app \
    --module libfoo.so --symbol Java_com_example_Foo_bar \
    --sig "(Ljava/lang/String;I)I" --launch
# 复现被测行为后：
.build-host/qtrace pull --device <serial> --package com.example.app -o .
.build-host/qtrace show qtrace-*.bin
```

`run` 会生成配置、push、通过 `hook-inject` 注入 `libqtrace.so`（ptrace + memfd，不需要 debuggable），
`--entry`/`--arg` 可换注入入口和参数。trace 输出默认落在目标 app 自己的 `files/` 下
（`/data/user/0/<pkg>/files/qtrace-%p-%t.bin`，CLI 会以 root 建目录并 chown），
也可以用 `--out` 指定；root 注入的 shell 进程可以直接写 `/data/local/tmp`。

- `--offset OFF`：strip 过的 so 按模块内偏移 hook；`--addr ADDR`：绝对地址。
- `--set key=value`（可重复）：任意配置键，如 `--set trace.max_insns=2000000 --set trace.scope=function`。
- `--config-file F`：直接推一份手写配置（绝对地址、大预算这类生成器没有的写法）。

  生成的和手写的配置都会先在主机上用设备端同一个解析器校验：键名或取值写错直接报错，
  不会推到设备（在设备上这类错误只出现在 logcat 的 `config error` 里，hook 不会装上）。

取回用 `qtrace pull`：`qtrace pull --package PKG [-o DIR]` 或 `--dir /data/user/0/<pkg>/files`，
走 `adb exec-out`，二进制不被改写。

### JNI 自测

```bash
bash test/run-device.sh [serial]
```

覆盖：t_add（返回值）、t_mem（内存读写值）、t_bl（BL 参数/符号）、t_fp（FP 参数/返回值）、
t_str（返回字符串）、t_strlen（参数字符串）、t_callstr/t_callstr2（BL 的字符串参数，字面量与栈上
字符串都验证）、t_rec（重入）、t_bigframe（1KB 栈帧，验证真实栈在 trace 期间不被占用）、
多线程（每线程独立 trace 文件），以及注入 `com.android.settings`
后的 JNI selftest（真实 JNIEnv + jstring 解码）。

## 配置

```
target.module  = libfoo.so        # 或 target.addr = 0x...
target.symbol  = Java_com_...     # 目标函数
target.offset  = 0x10000          # 或：模块内偏移（strip 过的 so / VMP 解释器）
target.sig     = (Ljava/lang/String;I)I   # Java 签名（驱动 JNI 解码；非 JNI 目标留空）
trace.modules  = libc.so,libart.so        # 额外 instrument 的模块（默认只有目标模块）
trace.regs     = changes|all|none         # 默认 changes
trace.mem      = none|w|r|rw              # 默认 none（每次内存访问都要回调，最贵）
trace.strings  = off|on                   # 默认 off：BL 参数/RET 值的字符串探测
trace.symbols  = off|on                   # 默认 off：只写 模块+偏移；on 再查 ELF 符号表
trace.asm      = on|off                   # 默认 on：反汇编文本（按 pc 缓存）
trace.calls    = on|off                   # 默认 on：写 CALL/RET 记录
trace.syscalls = off|on                   # 默认 off：给每条 SVC 写一条 CALL 形记录（a0=号）
trace.calls_only = off|on                 # 默认 off：不写逐指令 INSN 行，只留 CALL/RET（+MEM）
trace.fp       = off|on                   # 默认 off：RET 记录里的 q0
trace.max_insns = 500000
trace.max_mem   = 200000
trace.max_threads = 8             # 同时 trace 的线程数上限
trace.block_signals = off         # run 期间屏蔽 SIGUSR1/2、SIGALRM、SIGPROF 等
trace.out      = /data/local/tmp/qtrace-%p-%t.bin
trace.format   = bin|jsonl|text      # 默认 bin（紧凑二进制，最快、最小）
trace.max_bytes = 0                   # 0=不限制（默认）；否则 1 MiB..5 GiB 全局预算
trace.flush_ms = 1000                 # L1 缓冲最长滞留时间，0=只在写满/退出时落盘
trace.scope = module                  # function：只插桩 [target, target+scope_bytes)
trace.scope_bytes = 0x400             #   用来盯一个小分发函数，调用方其余代码原生执行
trace.granularity = insn|block        # block：只在基本块入口回调，几亿条指令的调用也能追
trace.repeat = 0                      # block 采样：每块最多记 N 次（0=每次）
trace.always = 0x14734,0x14740,...    # block 采样：这些块每次都记（VM 调度/树节点）
                                      # block + trace.mem：内存访问记 mem_pc，只随被记录的块
```

默认组合只产出一条记录必需的东西：`模块+偏移`、反汇编、变化的寄存器。符号名、字符串探测、
内存读写都是显式开关——`--set trace.symbols=on --set trace.strings=on --set trace.mem=rw`
（或 `qtrace run --symbols on --strings on --mem rw`）。符号/反汇编按 pc 只做一次（16 K 直接映射
缓存），记录本身按 64 KiB 窗口批量入 L1，不再每条记录 malloc、加锁或读时钟。

`trace.max_insns`/`trace.max_mem` 按**线程累计**：达到后该线程写一条 `end reason=insn-limit`
并停止 trace，之后该线程的调用原生执行。只想留前几次调用时用 `trace.max_bytes` 或 pull 得早一点。

## 速度（Pixel 5，实测）

`test/bench-device.sh` 用 `t_spin` 跑一个 400 万条原生指令的循环（500k 次迭代），
端到端（QBDI 回调 → 记录 → 缓冲 → 落盘）：

| 配置 | 耗时 | 轨迹大小 | 速率 |
|---|---|---|---|
| 旧版默认（mem=rw, strings=on） | 5.52 s | 164 MB | 0.72 M insn/s |
| 新版同配置 | 2.62 s | 164 MB | 1.53 M insn/s |
| 新版默认（mem=none, symbols=off） | 1.53 s | 135 MB | 2.61 M insn/s, 88 MB/s |
| 新版默认 + block 粒度 | 0.30 s | 45 MB | 13.2 M insn/s |
| 新版默认 + block + repeat=1 | 0.23 s | 400 B | 17.3 M insn/s |

（`block` 的 insn/s 是覆盖到的执行指令数，轨迹只按块集合增长。）

结论：**写出路径本身不是瓶颈**——主机上单线程记录路径 2.5–5.3 GB/s（`unit/bench_writer.cpp`，
`unit/run.sh` 会跑）。设备上 1 GB/s 的逐指令轨迹做不到：QBDI 的 PRE/POST 回调本身约
200–300 ns/指令，这条上限在回调里，与本工具的记录格式化无关（`trace.asm=off` 实测同速）。
要覆盖上亿/十亿条指令的调用，用 `trace.granularity=block`（+ `trace.repeat`/`trace.always`）：
每秒约 1,300 万条指令的执行覆盖，轨迹大小按基本块集合而不是指令数增长。

## 输出格式

默认 `bin`：QTRB 二进制、每线程一个文件、小端、长度前缀 UTF-8，**符号和汇编做字符串驻留**
（只写一次，后面按 id 引用），所以比 JSONL 小 3 倍以上、写入也更快。

```bash
qtrace show trace.bin            # 解码成人类可读
qtrace show trace.bin --jsonl    # 转成 JSONL，jq/脚本直接抽
```

记录类型：`meta / str / insn / mem / mem_pc / call / ret / jni / jniret / end / trunc / block`，
布局见 `device/trace_format.h`（字段级注释）。`jsonl`/`text` 模式仍然可用。

`block` 粒度下 `trace.mem != none` 时会额外写 `mem_pc` 记录（kind=11，`pc` 是发起访问的
指令）；它只跟随被记录（未被 `trace.repeat` 采样掉）的块，所以体积由块集合决定。

### 写入路径（二级缓冲）

被 trace 的函数每执行一条指令都要产生记录，直接 `write()` 会被系统调用拖死。所以写入分两级：

- **L1**：每个 trace 线程一个 1 MiB 内存缓冲，记录先 append 进去；攒满 1 MiB 或超过
  `trace.flush_ms`（默认 1000ms）才把整块交给 L2。全程只在用户态 memcpy。
- **L2**：全局共享的批次队列 + 一条独立 `qtrace-flush` 线程，由它统一 `fwrite + fflush`
  到各线程自己的文件。trace 线程不碰磁盘 I/O，不会被慢存储卡住。
- 进程退出时 `atexit` 会 flush 所有 writer；也可以显式调用 `qtrace_flush()`（JNI selftest 就这么做）。
- 默认**不限制总大小**（`trace.max_bytes = 0`），trace 到目标函数返回/停止为止。需要硬上限时再设
  1 MiB..5 GiB。
- 代价：崩溃时最多丢最后 `flush_ms` 窗口的数据。实时观察用默认 1s 即可，压测可调大。

### 体积上限

`trace.max_bytes`（0 或 1 MiB..5 GiB，默认 0 = 不限制）是**整个进程所有线程 trace 文件的总预算**。
非 0 时写满会在触发上限的文件里追加一条 `trunc` 记录，所有 writer 停止写入、VM 停止插桩
（被 trace 函数继续原生执行），所以总大小稳定在 `max_bytes + 9 字节`，不会随运行时间增长。

## JSONL 记录示例

```json
{"k":"meta","v":2,"pid":123,"tid":456,"module":"libfoo.so","target":"...","sig":"...","modules":"","base":"0x7f00000000","tramp":"0x7f40000000","target_off":2920,"patch":1}
{"k":"jni","n":1,"args":[{"i":2,"t":"L","v":"\"hello\""},{"i":3,"t":"I","v":"41"}]}
{"k":"insn","n":1,"pc":"0x...","sym":"orig(t_add)+0x0","asm":"add w0, w1, w0","chg":{"x0":["0x14","0x2a"]}}
{"k":"mem","n":3,"op":"r","addr":"0x...","sz":4,"val":"0x5"}
{"k":"call","n":4,"pc":"0x...","tgt":"0x...","sym":"libqtarget.so+0x49c0 plt+0x0","args":{"x0":"0x14"},"strs":{"x0":"\"abcd\""}}
{"k":"ret","n":6,"pc":"0x...","x0":"0x2a","q0":"0x...","str":"\"hello\""}
{"k":"jniret","n":1,"v":"51"}
{"k":"end","reason":"return","insns":6,"ret":"0x2a"}
```

## 字符串判定（安全边界）

- 只在值看起来像用户空间指针时探测；读取走 `process_vm_readv(self)`，**由内核完成拷贝**：
  未映射页返回 EFAULT，不会在 QBDI 回调里触发 SIGSEGV（信号会杀掉被 trace 进程）。
- 读取窗口 ≤64 字节，且只读内核实际返回的可读前缀；不跨映射。
- 内容判定：窗口内必须 NUL 结尾、全部字节可打印 ASCII（含 \t\r\n）、可见长度 ≥3；
  输出缓冲区按最坏转义（每字节 `\xNN`）预留并做 cap 校验。
- 4 字节 ASCII 判定完全不碰内存。
- 它仍是**启发式**：二进制里碰巧可打印的字节会误报（如 x7 的 `'rame'`），
  短于 3 字节、非 ASCII/UTF-16、64 字节内无 NUL 的字符串会漏报。只用于展示，不参与控制流。
- 若内核/策略不允许 self `process_vm_readv`，回退到"按 maps 可读性 + 限长直接读"，
  这时存在 munmap 竞态窗口；正常 Android 内核走不到这条回退。

## xdec 集成（trace → IL / VMP）

trace 可以交给 [xdec](https://github.com/zhuzhu-Top/xdec) 做反编译和反虚拟化。
xdec 全量源码已 vendored 在 `tools/xdec/`，`bash tools/xdec/build.sh` 构建一次即可。

```bash
# 一条命令：tracedb 引擎、反编译入口和它调用的模块内函数、带 IL 的 trace IR、VM handler
python3 xdec/pipeline.py qtrace-*.bin --image libfoo.so -o out/
```

`pipeline.py` 做的事（也可以分步跑）：

```bash
# 1. 执行过的路径 -> xdec tracedb v6；--calls 另写 engine.calls/：按模块内调用嵌套的 callgraph
.build-host/qtrace export qtrace-*.bin -o engine/ --image libfoo.so --calls
xdec decompile libfoo.so 0x780 --engine engine/ -o traced.c
#    入口调用的模块内函数按偏移直接反编译，不用再按 offset 上设备抓一次：
xdec decompile libfoo.so 0x10000 --engine engine.calls/ -o interp.c

# 2. 汇编抽象化 IR + trace 数据流（入口默认取 trace 里记的偏移）
python3 xdec/qtrace_ir.py qtrace-1.bin --image libfoo.so --tracedb engine/ -o trace.ir.json

# 3. VMP：dispatcher/handler/字节码恢复，再走 xdec FunctionBuilder
python3 xdec/vmp_handlers.py trace.ir.json -o handlers.json
python3 xdec/lift_qvm.py --handlers handlers.json --ir trace.ir.json -o vm.c
```

`--calls` 利用了 xdec 按 `calleeTarget` 选覆盖这一点：导出函数只是一层包装时（VMP 加固的典型形态），
trace 一次就能列出它调用的每个模块内函数的调用次数、嵌套深度和占执行量的比例，并逐个反编译。
`pipeline.py` 据此判断入口是不是包装器，把解释器、handler 和被调函数的 IL 一并提升进 `trace.ir.json`。
实测 VMPacker：`vmp_hash` 自己只执行 17 条，100% 的执行在 `0x10000`；从这一份 trace 反编译出的
解释器与原先按 offset 抓第二次的结果逐字节一致，18 个 handler 各自反编译成独立函数。
amice 的 LLVM 级 VMP 同理还原成 `while (true) { switch (op) { ... } }`（3,329 个 MBA 表达式仍在）。
为此 tracer 补了两点：入口捕获 `x9–x17`（VMPacker 的 token 在 x16），以及 `target.offset`
（strip 后的解释器入口）。

- `export` 把每个 End 切出的调用写成 tracedb invocation，trampoline 里的指令映射回
  函数入口，条件分支的落空方向也写进 flow.row（否则 xdec 的 trace CFG 会丢块）。
  `--image` 用来剔除 `trace.modules` 里其它模块执行的行（它们在目标 so 里没有偏移）。
  截断或未知记录会告警（`--strict` 则失败）；`-o` 只覆盖自己的 engine 目录。
- `qtrace_ir.py` 按模块偏移把执行指令与 `xdec observe --to ssa --engine` 的 IL
  对齐，输出每条指令的 `il/ssa/regs/mem/call/strings/taken_to`。
- `vmp_handlers.py` 找间接跳转 dispatcher、其后的 handler entry、handler 效果摘要、
  trace 里恢复出的字节码（连续 1 字节读）和执行序列。
- `lift_qvm.py` 用执行序列推出 opcode→handler 映射，把字节码提升成
  `xdec::il::Function`，`decompile_from_il` 出 C，再用 `il::Interpreter` 与 trace
  的原始返回值做位精确比对。`bash xdec/demo-qvm.sh` 可离线复现（内置
  `test/qvm.c` 直接线程化 VM 的 trace 样本与 xdec fixture）。

细节与真实 VMP 的扩展点见 [`xdec/README.md`](xdec/README.md)。

## 设计要点

- **状态注入**：入口 thunk 保存 `x0–x17 / x18 / x29 / x30 / sp / fpcr / fpsr / q0–q7`，
  最外层调用切到每线程 dispatch 栈，把现场注入 `GPRState`，`vm.run(trampoline, 真实 LR)`。
  被 trace 函数跑在自己的真实栈上，栈参数、ART 栈扫描、浮点返回值都保真。
- **重入**：dispatcher 发现本线程 `depth>0` 时只复制现场并让 stub 恢复寄存器、`b trampoline`
  原生执行，靠 QBDI ExecBroker 回到外层 VM（不嵌套 `vm.run`，也不再切栈）。
- 只 instrument 目标模块 + trampoline 范围；它调到的 libc/libart 原生执行。
- BTI 进程：thunk/trampoline 入口都有 `bti c`；QBDI 开 `OPT_ENABLE_BTI`。

## 限制

- QBDI 不处理信号和 C++ 异常：被 trace 函数 `longjmp`/抛异常跑出 VM 会中断（QBDI 的固有限制）。
- `vm.run(start, LR)` 在 PC 到达 LR 时停止：若被 trace 函数内部恰好调用到同一地址，会提前结束
  （极罕见；结果是返回值不可信）。
- 每次调用都在 QBDI 里执行，开销大；用 `trace.max_insns/max_mem`、`trace.mem=w`、`regs=changes` 控制。
- 一个进程同时只 trace 一个目标（配置里一个 target）。
- 深层递归的重入路径很快，但每层仍会走一次 stub；极深递归建议只 trace 外层。
- 静态链接的 QBDI 让 `libqtrace.so` 约 66MB（后续可 gc-sections / 改链 libQBDI.so 压缩）。
