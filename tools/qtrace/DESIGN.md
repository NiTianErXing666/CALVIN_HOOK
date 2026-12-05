# qtrace — 基于 QBDI + CALVIN_HOOK 的 JNI 函数级 trace 工具（设计）

目标：给定目标 .so 里的一个函数（典型是 JNI native 实现），把**每一次调用的完整执行**记下来：
逐条汇编、符号、寄存器变化、内存读写（含值）、BL 调用点参数、RET 返回寄存器，
以及参数/返回值里的字符串（含 4 字节 ASCII）。输出人类可读文本或 JSONL，供离线分析。

## 0. 实现状态（2026-12-04）

已实现并实机验证（Pixel 5 / Android 14；shell 与 untrusted_app 两个域）：

- QBDI（源码构建，内含 LLVM 22）静态链接进 `libqtrace.so`；Enforcing 的 untrusted_app 下
  JIT 可执行内存可用，**不需要** `setenforce 0`。
- 入口 `bti c` + movz/movk thunk → `entry.S` 捕获 `x0–x17/x18/x29/x30/sp/fpcr/fpsr/q0–q7`
  → 最外层调用切每线程 dispatch 栈 → 注入 QBDI 状态 → `vm.run(trampoline, 真实LR)`。
- 重入：`depth>0` 时不再切栈，只复制现场并恢复寄存器后 `b trampoline` 原生执行。
- 最外层调用的 helper 现场保存在 **dispatch 栈**上：被 trace 函数运行期间，真实栈上不保留任何
  tracer 状态（否则函数栈帧变深会覆盖它；t_bigframe 用例专门验证）。
- 观测：逐条汇编/符号、寄存器差（x0–x28/lr/sp/nzcv）、内存读写含值、BL/BLR 参数与目标
  （PLT 标注）、RET 的 x0/q0、字符串与 4 字节 ASCII、FP 参数/返回值。
- JNI：真实 JNIEnv 下解码 jstring（`"hello jni"`）、基本类型参数与返回值。
- 测试：`unit/run.sh`（values/symbols/jni 解析/config+writer）+ `test/run-device.sh`
  （原生 10 个目标 + 多线程 + bin 解码 + 1 MiB 预算 + app 内 JNI selftest，共 45 项，全绿）。
- 真实 app 端到端：`test/app`（com.qtrace.demo）每秒调 `nativeCheckEnv()` 读
  `/proc/self/maps` 与 `/proc/self/status`；`qtrace run` 注入后抓到 9288 条指令、
  `/proc/self/maps` 字符串参数、`strcmp("magisk"/"frida"/"TracerPid:")`、
  `NewStringUTF` 与 `jniret "magisk=0 frida=0 tracer=0"`，不需要 debuggable。

未做：trace 地址/模块过滤、多目标同时 trace、QBDI 体积压缩（当前 .so 约 66 MB）、
信号/C++ 异常兜底（QBDI 固有限制）、host CLI 的离线符号化渲染。

### 0.0 输出格式与写入路径（2026-12-05）

默认输出改为 QTRB 紧凑二进制（符号/汇编驻留、小端、长度前缀），`qtrace show [--jsonl]`
解码；实测同一份 6 千条记录的 trace：JSONL 618 KB → bin 184 KB（约 3.35×）。

写入改为二级缓冲，避免每条指令一次系统调用：

- **L1**：每 trace 线程 1 MiB 内存缓冲，`Emit` 只做 append + 预算 CAS；满 1 MiB 或超过
  `trace.flush_ms`（默认 1000ms）才整块交给 L2。单线程压测 20k 次调用：bin 1.14s / 2.32MB。
- **L2**：全局 `deque<Batch>` + 条件变量 + 独立 `qtrace-flush` 线程，由它 `fwrite+fflush`；
  trace 线程不碰磁盘。`atexit` flush 所有 writer，另有显式 `qtrace_flush()`。
- `trace.max_bytes` 默认 **0 = 不限制**（trace 到函数返回/停止为止）；非 0 时（1 MiB..5 GiB）
  是进程级全局预算，写满后追加 `trunc` 记录并停止插桩，总大小固定在预算 + 9 字节。
- 队列/注册表放在堆上（`FS()`）不析构，避免进程退出时 flush 线程与静态析构死锁；
  每个 writer 的 `Emit`/`Flush` 由 `emit_mutex_` 串行化。

代价：进程崩溃最多丢最后一个 `flush_ms` 窗口。实时观察用默认 1s，压测可调大。

### 0.1 独立审核与修复（2026-12-04）

独立 review 报出 2 个 critical、4 个 high，已全部修复并被严格回归覆盖：

- **critical 重入覆盖结果上下文**：嵌套调用曾覆写 `Session::out`，外层恢复 sp/lr 时拿到嵌套值
  （`t_rec(4)` 实际返回 19）。改为嵌套用独立 `nested` 上下文，`depth` 在任何 JNI 调用前置位、
  RAII 递减。回归现在直接断言 probe 的 `t_rec(4)=10`。
- **critical helper 现场存于真实栈**：>272 字节栈帧会覆盖保存区。改为最外层在切到 dispatch 栈后
  再保存 x19/x20/x29/x30，真实栈在 guest 运行期间零占用；`t_bigframe(1)=102` + 进程退出码 0 验证。
- **high hook 先活后发布 tramp**：`HookInstall` 直接写入 `desc.tramp`（它在打补丁前发布）。
- **high JNI 带 pending exception / 错类型调用**：入口/出口先 `ExceptionCheck`，异常挂起时跳过解码。
- **high Symbolizer 刷新丢 elf_ok/plt**：刷新时一并继承。
- **high 可读区间缓存线程不安全且每次 miss 全量解析 maps**：改为 thread_local + 1s 节流。
- 其余：`bti jc` 落点、LR==0 直接走原生、End 记录 stop 原因、去掉未用的 ANALYSIS_OPERANDS、
  写文件失败自动停写、返回路径恢复 x1/v0–v3/x18/fpcr/fpsr、>8 字节内存访问不打印假值、
  trampoline 窗口常量统一、线程数上限竞争、CLI 临时文件/推送校验、selftest 后 detach。

遗留（已记录，未修）：QBDI 不处理信号/C++ 异常；`run(stop)` 对"内部调用恰好落在 LR 地址"会提前停
（需以"最后一条是 RET"判定，未做）；文件已删除的模块无法符号化；每指令的 vector 分配与符号锁
（性能项）；limits 只停止记录、不硬停 VM。

### 0.2 xdec 桥：tracedb、trace IR 与 VMP（2026-12-05）

QTRB 的消费端从"人读"扩展到"反编译器可处理"。xdec 全量源码 vendored 在
`tools/xdec/`（`bash tools/xdec/build.sh` 构建；上游 commit 与本地补丁见 `UPSTREAM.md`）：

- **QTRB v2**：META 追加 `module_base / tramp / target_off / patch_insns`。离线消费者
  不再靠符号名猜模块基址，也能识别 hook trampoline 里的指令。
- **tracedb v6 导出**（`qtrace export`，`host/tracedb_export.cpp`）：End 记录切分 invocation；
  trace.row 存模块偏移，callgraph.row 用 `calleeTarget = image_base + target_off` 做间接锚点，
  flow.row 写实际分支去向（条件分支的落空方向也写，否则 xdec 的 trace CFG 丢块）。
  trampoline 行按 `tramp + 4k → target_off + 4k` 映射回函数入口，跳回函数体的合成 `b` 丢弃。
  实测同一份 libdetect trace：`xdec decompile --engine` 还原出 fopen/fread/strstr/
  snprintf/NewStringUTF 的完整执行路径。
- **trace IR**（`xdec/qtrace_ir.py`）：跑 `xdec observe --to ssa --engine`，按模块偏移把每条
  执行指令与 lifted/SSA IL 对齐，附上寄存器 before/after、内存读写值、调用实参与字符串、
  实际去向；输出 `trace.ir.json`，覆盖率为执行 PC / 静态提升指令。
- **VMP 恢复**（`xdec/vmp_handlers.py` + `lift_qvm.py`）：间接跳转终止的块 = dispatcher，
  其后继 = handler entry，每个 invocation 记录 handler 执行序列；从 trace 的连续 1 字节读
  恢复字节码；用执行序列推出 opcode→handler 映射，再用 `xdec::il::FunctionBuilder` 构建
  虚拟 `il::Function`，`decompile_from_il` 出 C，`il::Interpreter` 与 trace 返回值位精确比对。
  样本 `test/qvm.c`（直接线程化 8 指令 VM）实测：6 个 handler、15 字节字节码、
  `return 0x3c6ef372fe94f822`，IL 解释器与实机 trace 一致。为让 `observe` 能用 trace 覆盖，
  xdec 的 `observe` 增加了 `--engine`（vendored 补丁 `tools/xdec/patches/0001-*.patch`）。
- **真实 VMP 实测**（2026-12-05）：VMPacker 把 22 条 ARM64 指令虚拟化成 505 B 字节码，
  执行膨胀 307×；xdec 从解释器 trace 还原出描述符表、字节码 XOR 解密
  （`key = token >> 24`）、逆向 PC 解码（`op ^ (key ^ ((pc*0xb9)&0xff))`）、0xee 停机
  和 `blr` 函数指针 handler 表，并直接反编译出 18 个 handler（PUSH_REG/POP_REG 等）。
  amice v0.1.6-beta.2 的 LLVM 级 VMP 膨胀 42×，xdec 还原成
  `while (true) { switch (op) { case 0x0..0x10 } }`，仍有 3,329 个 MBA 表达式。
  为此 tracer 修正：入口捕获 **x9–x17**（VMPacker 的 token 在 x16，原实现只存 x0–x8，
  VM 会返回 0）；新增 `target.offset` 供 strip 后的解释器入口使用；`vmp_handlers.py`
  增加 `call_dispatchers`（`blr` 型 handler 表）。样本输出在 `traces/vmpacker-interp.c`
  与 `traces/amice-interp.c`。

完整设计与真实 VMP 的扩展点见 `xdec/README.md`；`xdec/demo-qvm.sh` 可离线复现。

### 0.3 流程与健壮性修订（2026-12-05）

- **一次 trace 反编译整条调用链**：`qtrace export --calls` 额外写 `<dir>.calls`，callgraph
  按模块内调用嵌套（xdec 用 `calleeTarget` 选覆盖）。trace 一次导出函数，就能按偏移反编译
  它调用的解释器和每个 handler，不必再按 offset 上设备抓第二次；VMPacker 实测与两遍结果
  逐字节一致。flat engine 不受 `--calls` 影响（逐字节相同）。
- **`xdec/pipeline.py`**：一条命令跑完 engine → 反编译入口和占执行量大头的被调函数
  （给出深度、占比，判断入口是否只是包装器）→ `trace.ir.json`（解释器、handler、被调函数的
  IL 一并提升：VMPacker 38,110/38,127 行带 IL，原先只有入口的 17 行）→ `handlers.json`。
- **模块范围**：`--image lib.so` 按 PT_LOAD 范围剔除 `trace.modules` 里其它模块的行；
  原先它们被算成越界的模块偏移。
- **不再静默吞数据**：截断/未知记录在 `show`/`export`/`qtrace_ir` 里都会告警（`export --strict`
  直接失败）；`export -o` 只覆盖自己的 engine 目录，其它目录需 `--force`。
- **`vmp_handlers.py`**：每条指令只归属一次 handler 执行。原先计数被 handler 自身的执行次数
  放大（175 次执行 → 计数 ×175），且对 handler 数是 O(n²)：38k 条的 trace 从 220s 降到 0.26s。
- **host CLI**：`qtrace pull`（每线程一个文件，`adb exec-out` 取二进制）、`show` 支持多文件、
  `run --addr/--set key=value/--config-file`（配置在主机上用设备端同一个解析器校验，写错不推）。
- **`trace.scope = function`**：只插桩 `[target, target+scope_bytes)`，用来盯一个小分发函数
  而不拖慢调用方。

### 0.3 真机 DroidGuard init 抓取：四处修正（2026-12-05）

`re/dgdev/xdec_init/` 里那份完整 init trace（90,470,794 条 guest 指令、13.6M 次基本块进入）
是拿这套工具在真机上憋出来的；过程中暴露的四个问题都已在代码里修掉，回归在 `test/run-device.sh`：

1. **callee-saved 必须注入且必须回灌**（两个独立 bug，症状都是"被 trace 的函数一切正常，调用方随后崩"）：
   - `EntryCtx` 原来没有 x19–x28，`Run()` 又把 GPR 状态清零 → guest 以 x19–x28=0 起跑。
     被 trace 的函数自己 save/restore 不受影响，但它返回后**调用方**的 x19–x28 就成了 QBDI 引擎的
     残留值。DroidGuard 的回放线程就是这么崩的（init 返回后调用 ss，`JNIEnv*` 已经在 x19 里丢了）。
     现在入场按真实值注入，返回路径从 ctx 回灌给调用方。
   - 同一个错误在 **d8–d15** 上还有一份：返回路径只恢复 q0–q3（返回值），调用方的
     `double` 局部（DroidGuard 回放里的 `t0`）被 QBDI 的 FP 状态覆盖 → 打印出
     "init returned … in 88954 s"。现在 q4–q7 也从 ctx 回灌。
2. **sp 的归属**：被 trace 函数自己的尾声已经把 sp 恢复到调用方值；thunk 再按"入口 sp"设置一次，
   等于把调用方的栈整体错位（同一个回放线程随后用错位的 sp 读参数，崩在 guest VM 里）。
   `Run()` 现在在**正常返回**时回灌运行结束时的 sp，只有"中途被限额停住"才用入口 sp。
3. **`Writer::End` 之后要 Flush**：进程常在 traced 调用返回后立刻崩（钩子环境如此），
   End 记录留在 L1 缓冲里就永远丢了；现在每次 traced 调用结束都 flush（flush 线程本就每批 fflush，
   这样崩溃最多丢最后 1 s 的数据）。
4. **Symbolizer 按映射判覆盖**：一个模块可以被加载两次（相隔几 GB），APK 还会同时映射 dex。
   原来用 `[min(base), max(end)]` 一个区间，`the.apk` 的区间跨了半个地址空间，`target.addr`
   被解析成同名 libc++（META 里 base/off 全错，`trace.always` 全部落空）。现在 Module 保存每条
   映射的 (start, end, ELF vaddr)，符号值按 ELF vaddr 存、查表时用命中实例的 bias。

另外两条实测经验：

- **traced 代码里不能再有别的 inline hook**：dgcall 在 `the.apk` 里装了 6 个入口钩子
  （JNI 入口 + 记录发射器 0x104f8）。VM 在 QBDI 里执行到 `bl 0x104f8` 时命中钩子的
  `b`（跳去模块外），QBDI 的"非插桩调用"路径和钩子 trampoline 叠加，VM 状态会慢慢走偏
  （实测 init 在 5.1M 块时拿一个垃圾值去调 `NewGlobalRef`）。回放前用 `HookUninstall`
  把钩子全撤掉后，同一段 init 一路跑完。**要 trace 一个函数，就别在它的执行路径上留别的钩子。**
- **`trace.always` 的粒度是"块起点"**：比较树的 join（handler 尾巴 `b 0x14744` 的落点）
  常常在一条 fallthrough 路径上被"顺路穿过"（前一个块从 0x14720 一路走到 0x14754），
  这些地址不会成为块起点。把"包含这些地址的块起点"一并列进 always，才不会漏掉这部分调度。

> 第 1–7 节是 2026-12-04 的初版设计，键名与 CLI 以 [README](README.md) 为准。

### 0.5 逐指令 trace 提速（2026-12-06）

目标是默认只留"模块+偏移 / 反汇编 / 变化寄存器"，可选功能全部开关化，并测出真实上限。

- **默认值**：`trace.mem=none`、`trace.strings=off`（原来 rw/on），新增 `trace.symbols=off`、
  `trace.asm=on`。内存回调默认不安装；字符串探测只在显式打开时做。
- **按 pc 记忆化**：`InsnMemo[16K]` 直接映射，缓存 sym_id/asm_id/isCall/isRet。命中时不再调
  `getInstAnalysis`、不再查符号、不再对汇编文本做字符串哈希（原先每条指令都做，符号路径还带
  Symbolizer 的互斥锁和 ELF 查找）。`ANALYSIS_SYMBOL` 不再请求。
- **记录路径零分配**：`BinInsn/BinBlock/BinMem/BinMemPc` 直接写 L1 缓冲（原先每条记录一个
  `std::vector` + 拷贝），预算/截断/窗口逻辑集中到 `Begin/Slot/End`。L1 的锁每 64 KiB 取一次
  （外部 `qtrace_flush` 仍能安全插入），`clock_gettime` 改为每 256 条记录一次（原先每条一次，
  实测占 30% 时间）。
- **触发方式**：`qtrace run --mem/--strings/--symbols/--asm/--fp`；生成的配置只在显式要求时写这些键。
- **实测**（Pixel 5，400 万条指令的 `t_spin` 循环，`test/bench-device.sh`）：旧库旧默认 5.52 s →
  新库新默认 1.51 s（3.7×，2.65 M insn/s，89 MB/s）；同配置 5.52 → 2.58 s（2.1×）。
  主机上记录路径 2.5–5.3 GB/s（`unit/bench_writer.cpp`），瓶颈在 QBDI 的 PRE/POST 回调
  （约 200–300 ns/指令），不在格式化/写盘。逐指令 1 GB/s 在这个引擎上不可达；上亿条指令用
  `trace.granularity=block`（每秒约 1300 万条指令覆盖，轨迹按块集合增长）。
- **`qtrace pull` 修复**：原先 `ls 'dir/prefix*'` 把通配符引掉，永远 "nothing matches"；
  现在对前缀做字符校验后裸拼，`exec-out` 取回逐字节一致（回归新增该检查）。
- **模块基址修正**：16 KB `p_align` 的 so 里 R 段（vaddr 0）和 RX 段（vaddr 0x4000）共享
  文件页 0；`VaddrOf` 原来取第一个命中段，把 RX 映射算成 vaddr 0，`module_base` 高了一页，
  tracedb 行偏移全部偏 0x4000（xdec 报 "entry address is not mapped"）。现在按映射的可执行位
  选段、按页对齐算 vaddr；回归里加了一项 `target_off == nm 的 ELF vaddr`。

---

## 1. 总体形态

```
┌──────────────────────────── PC ─────────────────────────────┐
│ qtrace (host CLI)                                            │
│   push libqtrace.so / 生成配置 / 通过 hook-inject 注入        │
│   pull 轨迹 / 离线符号化 / 过滤 & 渲染                        │
└───────────────────────────┬──────────────────────────────────┘
                            │ adb
┌───────────────────────────▼──────────────────────────────────┐
│ 目标进程（被注入）                                             │
│  libqtrace.so = CALVIN_HOOK(内联 hook) + libQBDI.a + tracer   │
│                                                              │
│  目标函数入口 ──B──► gate ──► per-target thunk ──► dispatcher │
│                                                      │       │
│                                    QBDI VM（每线程）──┘       │
│                                    执行原函数（trampoline 起） │
│                                    ├ inst/regs 回调           │
│                                    ├ mem 回调                 │
│                                    └ call/ret/JNI 语义        │
│                                                              │
│  writer ──► /data/local/tmp/qtrace-<pid>-<tid>.jsonl          │
└──────────────────────────────────────────────────────────────┘
```

- **只 trace 目标函数这一次调用**：hook 拦住入口，QBDI 从入口开始执行到它返回，
  期间执行的是原函数本身（不是重放），副作用只发生一次。
- 目标模块默认是唯一 instrumented 范围；它调到的 libc/libart 等以原生方式执行
  （QBDI ExecBroker 负责回边），不产生噪音；需要时用 `--modules` 加。

## 2. 入口模型：状态注入 + run-until-LR（不是 vm.call）

QBDI 的 `vm.call(fn, args)` 用参数表和**虚拟栈**执行，用在 JNI 上有三个问题：
栈参数（>8 个）取不到、栈不是线程真实栈（ART 栈扫描/挂起会出问题）、
返回值只给 x0（float/double 拿不到）。

因此采用**状态注入**：

1. hook 的 replacement 是一个 per-target thunk（汇编），入口时保存
   `x0–x8, x18, x29/lr, 真实 sp, fpcr/fpsr` 到描述符上下文，`x9–x17` 另存进 thunk 的
   80 字节栈帧（VMPacker 这类非标准 ABI 从 x16 传 token）；
2. 切到**每线程独立 dispatch 栈**（避免和被 trace 函数抢同一段栈），调用 dispatcher；
3. dispatcher 把保存的值写进 `vm->getGPRState()`：
   `x0–x17`、`x19–x28`、`sp = 真实 SP`、`lr = 真实 LR`、`x18`、`q0–q7`、`fpcr/fpsr`，
   其余清零（callee-saved 为什么必须注入、返回时为什么必须回灌，见 0.3）；
4. `vm->run(trampoline, 真实 LR)` —— 原函数在自己的真实栈上跑，结束时 `ret` 到真实 LR，
   QBDI 在 stop 地址前停下；
5. dispatcher 返回后，thunk 恢复现场：`sp` 取**运行结束时的值**（正常返回时函数尾声已恢复，
   中途停住才用入口值）、`x0` 取返回值（float/double 取 `FPRState.v0`）、
   `x19–x28`/`q4–q7` 回灌调用方的值，`ret` 回调用方。

收益：栈参数天然可见；被 trace 函数的栈帧与原生调用完全一致（ART 的栈扫描/挂起信号
看到的是正常 native frame）；返回值保真。

入口的第一段（trampoline，含 `bti c` + 被重定位的 1~3 条原指令）用
`addInstrumentedRange(tramp, tramp+64)` 纳入范围，trace 里标注为 `target+0` 的替身。

**重入**：被 trace 函数（或它调用的代码）再次调用被 hook 的入口时，gate → thunk，
dispatcher 发现本线程 `in_trace > 0`，走 "native 原函数" 分支：恢复保存的寄存器并
`b trampoline`，让这次嵌套调用不经过 QBDI；返回地址由 QBDI ExecBroker 接管，外层 VM 继续。

## 3. 模块划分

```
tools/qtrace/
├── DESIGN.md
├── CMakeLists.txt
├── build.sh                     # 构建 QBDI(或引用预编译包) + libqtrace.so + host
├── device/
│   ├── agent.cpp                # 入口：读配置、找目标、装 hook、线程登记、退出 flush
│   ├── target.h/.cpp            # 目标解析（模块+符号 / 地址 / 可选 Java 方法→native）
│   ├── thunk.h/.cpp             # 生成 per-target 汇编 thunk（描述符地址 movz/movk + b common）
│   ├── entry.S                  # qtrace_entry_common：保存现场、切栈、调用 dispatcher、恢复
│   ├── dispatcher.h/.cpp        # 会话、每线程 VM 池、重入、超时/上限、返回值写回
│   ├── vm.h/.cpp                # QBDI 封装：Options、instrumented 范围、回调注册
│   ├── callbacks.h/.cpp         # PREINST 快照 + POSTINST（汇编/寄存器差/调用/返回/内存）
│   ├── jni_decode.h/.cpp        # Java 签名解析、jstring/jobject/jarray 解码
│   ├── values.h/.cpp            # 字符串启发、4 字节 ASCII、hexdump、可读性检查
│   ├── symbols.h/.cpp           # /proc/self/maps + ELF symtab/dynsym + PLT 名字解析
│   ├── writer.h/.cpp            # 文本/JSONL、缓冲、上限、多 sink
│   └── config.h/.cpp            # 配置解析（key=value 或 JSON）
└── host/
    └── qtrace.cpp               # push/inject/pull/离线符号化/渲染
```

依赖复用：
- **CALVIN_HOOK `hook_sdk`**：`HookInstall/HookUninstall/HookResolveSymbol`，内联 hook 与符号解析。
- **hook-inject**：注入 `libqtrace.so` 到目标进程。
- **sohook 的 ELF 解析思路**：设备侧改写成基于 libc 的简化版（malloc/open），不必 freestanding。

## 4. 观测内容与记录规则

### 4.1 指令（每条）

`PREINST` 回调只做一件事：把 `GPRState`（x0–x28/lr/sp/nzcv/pc，约 34 字）快照到线程缓冲。
`POSTINST` 回调产出记录：

| 字段 | 来源 |
|---|---|
| `pc` | `InstAnalysis.address` |
| `asm` | `InstAnalysis.disassembly` |
| `sym` | `symbolName + symbolOffset`，否则自研符号解析 |
| `chg` | PRE 快照 vs 当前 `GPRState` 的差（只列变化寄存器）；`--regs all` 全列 |
| `fchg` | q0–q31 差（`--fp` 时） |
| `mem` | 同指令的 `getInstMemoryAccess()` |

### 4.2 内存

注册 `addMemAccessCB(MEMORY_READ_WRITE, cb, POSTINST)`，cb 内对每个 `MemoryAccess` 记录：

```
{op: r|w, addr, size, value, str?}
```

`value` 由 QBDI 直接给（`OPT_DISABLE_MEMORYACCESS_VALUE` 可关掉以省开销）。
`--mem w|r|rw|none`、`--mem-range lo-hi` 过滤；单指令访问数上限防爆。

### 4.3 调用（BL / BLR）

`InstAnalysis.isCall`：

- 参数：取 **PRE 快照**的 `x0–x7`（BLR 的目标也取自上一条指令后的寄存器值）；
- 目标：直接 BL 的立即数 / BLR 的寄存器值；地址 → `symbols` 解析
  （module+offset，PLT 桩解析到导入符号名，如 `memcpy@plt`）；
- 对每个参数跑字符串启发，命中就附 `str`。

### 4.4 返回（RET）

`InstAnalysis.isReturn`：取 POST 状态的 `x0`（+ `q0` 当 `--fp`），跑字符串启发。
同时给整次会话的最终返回值（thunk 写回的那个）。

### 4.5 字符串启发（`values`）

- **指针串**：地址落在可读映射内 → 读最多 64 字节；要求全部可打印 ASCII（含 `\t\r\n`）
  且遇 NUL 终止，长度 ≥ 3（可配）；输出 `"..."`（非打印字符转义）。
- **4 字节串**：值的低 32 位四个字节都是可打印 ASCII → 输出 `'ABCD'`（大小端都试）。
- 只读、限长、先查映射，绝不盲解引用。

### 4.6 JNI 入口/出口

`--sig "(JLjava/lang/String;I)J"` 给出 Java 签名：

- 入口：`x0 = JNIEnv*`，`x1 = jobject/jclass`，其后按签名解码：
  - `jstring` → `GetStringUTFChars`（限长）复制后立即 Release；
  - `jobject` → `GetObjectClass` + `GetClassName`（可配，可能触发类加载）；
  - 数组 → `GetArrayLength`（+ 有界元素）；
  - 基本类型按位宽取值。
- 出口：按返回类型解码；`jstring` 返回值同样转字符串。

签名缺失时退化为：打印 x0–x8 原始值 + 字符串启发。

## 5. 输出格式

### JSONL（默认，机器可读）

```json
{"k":"meta","v":1,"pid":123,"tid":456,"module":"libfoo.so","base":"0x7f...","target":"0x7f... Java_com_x_y","sig":"(JLjava/lang/String;)I","args":[{"i":1,"t":"jstring","s":"hello"}]}
{"k":"insn","n":1,"pc":"0x...","sym":"Java_com_x_y+0x2c","asm":"ldr x0, [x1, #8]","chg":{"x0":["0x0","0x7f..."]}}
{"k":"mem","n":1,"op":"r","addr":"0x7f...","sz":8,"val":"0x1","str":"..."}
{"k":"call","n":2,"pc":"0x...","tgt":"0x...","sym":"memcpy","args":{"x0":"...","x1":"...","x2":"12"},"strs":{"x1":"hello world"}}
{"k":"ret","n":3,"pc":"0x...","x0":"0x2a","q0":"0x..."}
{"k":"end","reason":"return","insns":1234,"ret":"0x2a"}
```

### 文本（`--format text`，人类看）

```
[tid 3456] Java_com_x_y+0x2c  ldr x0, [x1, #8]            x0=0x0 -> 0x7f8c0010
[tid 3456] Java_com_x_y+0x30  bl memcpy(x0=0x7ff..., x1="hello", x2=12)
[tid 3456] return x0=0x2a "oi"
```

## 6. 配置与 CLI

设备侧配置 `/data/local/tmp/qtrace.cfg`（host CLI 生成）：

```
target.module = libfoo.so
target.symbol = Java_com_example_Foo_bar
target.sig    = (JLjava/lang/String;I)J
target.ret    = jlong
trace.modules = libfoo.so            # 逗号分隔，可加 libc.so（注意量）
trace.regs    = changes|all|none
trace.mem     = rw|w|r|none
trace.strings = on|off
trace.fp      = on|off
trace.max_insns = 500000
trace.max_mem   = 200000
trace.out     = /data/local/tmp/qtrace-%p-%t.jsonl
trace.format  = jsonl|text
safety.block_signals = on|off
```

Host CLI：

```
qtrace run  --package com.example.app --module libfoo.so --symbol Java_... \
            --sig "(JLjava/lang/String;)I" [--launch] [--out trace.jsonl] [-- <app args>]
qtrace pull --package com.example.app
qtrace show trace.jsonl --so path/to/libfoo.so      # 离线符号化 + 渲染
```

## 7. 里程碑

| # | 内容 | 验收 |
|---|---|---|
| **M0** | QBDI Android arm64 构建（源码 LLVM 22 或 CI 包）；注入测试 app 里建 VM、instrument 本模块一个函数、状态注入 run、打印 10 条指令 + 1 次内存访问 | 设备 logcat 输出正确汇编/寄存器/内存值；确认 execmem 策略（见风险 1） |
| **M1** | hook 一个测试 .so 的符号；thunk/状态注入/重入；PRE/POST 回调；文本输出 asm+chg；返回值保真 | 测试函数返回值与原生调用一致；trace 行数=指令数；重入不崩 |
| **M2** | 内存 rw + 值；BL 参数/符号；RET；字符串启发；JNI 签名解码；JSONL | 测试 JNI 方法（含 jstring 参数/返回值）全部字段正确 |
| **M3** | 符号模块（module+offset、PLT→导入名）；host CLI（push/inject/pull/show）；离线符号化 | 对真实 app 的一条 JNI 调用拿到可读 trace |
| **M4** | 每线程 VM 池/上限、过滤器（模块/地址范围/指令数）、信号屏蔽、体积与性能、文档、测试矩阵 | 压测不崩、trace 文件不失控、README |

## 8. 风险与对策

1. **Android 10+ execmem**：QBDI 的 JIT 走匿名 RW→RX；官方 Frida 文档要求 `setenforce 0`。
   - M0 先验证：`magiskpolicy --live "allow untrusted_app self:process execmem"` 或临时 permissive；
   - 生产化可选：给 QBDI 打 Android 分配器补丁（memfd + RW/RX 双映射 / 文件背书），
     需要改 `llvm::sys::Memory` 适配层，风险中等，放在 M4。
2. **BTI/PAC**：默认开 `OPT_ENABLE_BTI`（非 BTI 进程里 `bti c` 是 NOP）；PAC 先测，
   必要时 `OPT_BYPASS_PAUTH`。
3. **ART 栈扫描/挂起**：用真实 SP + 真实 LR 作为 stop，native frame 与原生一致；
   M1 用"JNI 方法里回调 Java"的用例验证。
4. **信号**：QBDI 不处理信号。`safety.block_signals` 在 run 期间屏蔽异步信号；
   SIGSEGV 等同步信号仍会破坏 VM，文档标注。
5. **重入**：`in_trace` 守卫 + 原生 trampoline 分支；M1 用递归函数验证。
6. **性能**：PERINST 分析 + 内存值是大头。提供 `--regs changes`、`--mem w`、地址/模块过滤、
   指令/事件上限；trace 写入用每线程缓冲 + write(2)，不经过 stdio。
7. **保真**：x18（SCS）、FPCR/FPSR、callee-saved 初值都要按入口真实值注入；
   M1 用带 FP 和 SCS 的测试函数核对。
8. **构建成本**：QBDI 内含 LLVM 22 源码构建（数十分钟、数 GB）。先试 CI 的 Android 包，
   不行再源码构建并缓存；版本锁 commit。
9. **线程**：每线程 VM 有内存开销；池化 + 上限（如最多 8 个线程各一个 VM），
   其它线程直接透传（不 trace）。
10. **目标定位**：strip 掉本地符号的 .so 用 `--addr`；后续可加"Java 方法→ArtMethod→native 入口"
   的解析（复用 CALVIN_HOOK 的 ART 结构知识），列 M4。

## 9. 测试计划

- **合成库**：`libtarget` 加 `qtrace_probe(int, const char*, ...)`：
  含 FP 运算、BL/BLR、条件分支、栈参数、递归、内存读写、返回字符串指针。
- **JNI 测试 app**：一个 debug 包，`nativeProbe(String, int)` 内部 `CallVoidMethod` 回 Java，
  验证 ART 栈扫描；另加 `RegisterNatives` 与静态注册两种。
- **真实 app**：选一个自研或开源 app 的 JNI 函数，验证符号/PLT 解析与性能。
- **回归**：M1 起把"返回值一致 + 关键记录存在"做成脚本（类似 sohook 的 run-matrix）。

## 10. 关键接口草案

```cpp
// dispatcher.cpp
struct TargetDesc {                 // 每目标一份，thunk 里 movz/movk 加载其地址
    void *target;                   // 被 hook 的函数
    void *trampoline;               // HookInstall 返回的 orig
    uint32_t patch_insns;           // 1..3，trampoline 里替身的原指令数
    char module[64], symbol[64];
    char sig[128];                  // Java 签名（可空）
    int ret_kind;                   // INT/VOID/FLOAT/DOUBLE/OBJECT
};

struct EntryCtx {                   // entry.S 填
    uint64_t x[9];                  // x0..x8
    uint64_t x18, x29, lr, sp;
    uint64_t fpcr, fpsr;
};

intptr_t qtrace_dispatch(TargetDesc *d, EntryCtx *ctx);   // 返回 x0；FP 返回走 d->ret_kind
```

```cpp
// vm.cpp
class ThreadVM {
    QBDI::VM vm;
    void configure(const TargetDesc &d);   // Options: ENABLE_BTI; 范围: 模块 + trampoline
    bool runFrom(EntryCtx *ctx);           // 注入 GPR/FPR，run(tramp, ctx->lr)
    uint64_t retX0(); double retD0();      // 返回值
};
```

```cpp
// callbacks.cpp
QBDI::VMAction preInst(VM*, GPRState*, FPRState*, void*);    // 快照
QBDI::VMAction postInst(VM*, GPRState*, FPRState*, void*);   // insn/chg/call/ret
QBDI::VMAction memAccess(VM*, GPRState*, FPRState*, void*);  // getInstMemoryAccess()
```

---

## 附：与 CALVIN_HOOK 现有能力的关系

- 本工具**不修改** CALVIN_HOOK 引擎；`hook_sdk` 只作为内联 hook 提供者。
- 与 `sohook`（离线静态 patch）互补：sohook 解决"加载前就 hook"，qtrace 解决"运行期观测"；
  两者共用"入口补丁 + trampoline"的心智模型。
- 注入链路直接复用 `hook-inject`（ptrace + 远程 mmap/memfd），目标进程无需 debuggable。
