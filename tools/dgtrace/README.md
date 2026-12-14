# dgtrace — DroidGuard init/ss native 数据流追踪

状态：**v0.1 已跑通**（2026-12-10，Pixel 5 / GMS 26.46.33 / VM client `4649…`，
lib 偏移 `libdF3C3742283BF.so`）。

已实测：

- 注入 `com.google.android.gms.unstable`，在 ART 层截获 `initNative`/`ssNative`，
  全程**不修改 DroidGuard 的 .so 代码**、**不 hook libc**。
- capture 模式：init/ss 参数（14 组 kv 含 `dihi_key`）、Bundle、ctx、256×16B 槽、
  `ss()` 返回体全部落盘；PI Checker 保持 **三绿**。
- trace 模式（ss）：`qtrace_run_call` 在 QBDI 下执行真实 ss 并返回其结果，
  返回体与原生一致，PI 仍**三绿**。
- trace 模式（init）：**异步 shadow replay**（原生先跑、QBDI 另线程重跑，结果丢弃）。
  同步 replay 会让 init 延迟 ~30s，客户端中止请求、ss 退化为短包（5.9KB），故必须异步。
  已实测：单次 replay ~29 s，`max_bytes` 生效（cap+7 B），replay 期间 ss 仍返回
  正常 38 KB 体；最终 capture 复测 PI **三绿**。

## 设计约束与关键手法

1. **不动 DG .so**：DG 会自哈希模块；任何内联 hook 都可能触发自检。
2. **ART 边界截获**：
   - 先临时把 JNIEnv 函数表里的 `RegisterNatives` 槽改成我们的 stub（数据修改，
     不建 trampoline）；DroidGuard 注册 7 个 native 时拿到 class/fnPtr。
   - **立刻把表槽还原**（`RestoreRnSlot`）。实测：不还原时 PI 变 PASS/FAIL/FAIL；
     还原后恢复三绿——说明 DG 会做 JNI 表完整性检查，但只在其后某个时点。
   - 用 `ArtMethod` data 指针（+0x10/+0x18）把 initNative/ssNative 指向我们的 stub。
3. **QBDI 直接调用**：`qtrace_run_call(fn, gpr[8], stack_args, n_stack, ret_kind, …)`
   合成调用栈（>8 参数放栈上）、x30 指向 `ret` 哨兵、只插桩目标模块。
   不通过 HookInstall，不产生额外可执行映射。
4. **无 libc hook**：采集面在 trace 里作为 BL/CALL 记录观察，不在运行时拦截。

## 构建

```bash
cd 云机插件化/CALVIN_HOOK/tools/dgtrace
bash build.sh        # -> .build-device/libdgtrace.so（约 66 MB，含 QBDI）
```

依赖：NDK 29、CMake 4.1.2、`云机插件化/QBDI/build-android/libQBDI.a`（已构建）。

## 用法

```bash
# 0) 设备状态
python3 host/dgtrace.py --serial <serial> doctor

# 1) 基线采集（不改裁决）：
#    startService 先把 unstable 进程拉起来（此时 the.apk 还没加载），
#    注入 payload 装好 RegisterNatives 槽，再点 CHECK 触发请求。
python3 host/dgtrace.py --serial <serial> capture --out out/cap1 --mode capture

# 2) trace ss（QBDI 替换执行，返回真实结果）
cat > /tmp/ss.cfg <<'EOF'
trace.granularity = insn
trace.calls_only = on
trace.strings = on
trace.symbols = off
trace.max_insns = 100000000
EOF
python3 host/dgtrace.py --serial <serial> capture --out out/ss1 \
    --mode trace --only ss --trace-cfg-file /tmp/ss.cfg

# 3) trace init（异步 shadow，不破坏本次请求）
python3 host/dgtrace.py --serial <serial> capture --out out/init1 \
    --mode trace --only init --single --trace-cfg-file /tmp/init.cfg

# 4) 分析
python3 host/analyze.py out/ss1/trace_ss_2.bin --out out/ss1/ana
```

设备端目录：`/data/data/com.google.android.gms/files/dgtrace/`

| 文件 | 内容 |
|---|---|
| `events.jsonl` | 结构化事件（module/init_enter/init_exit/ss_enter/ss_exit/ctx/init_trace/ss_trace） |
| `dgtrace.log` | 文本日志（含 swap 偏移、table patch/restore、trace rc） |
| `init_<seq>_prog.bin` | initNative 收到的 bytecode |
| `ctx_<seq>_<phase>.bin` | ctx 原始字节（0x1800）；`slots_*` 为 256×16B 槽 |
| `ss_<seq>_ret.bin` | ssNative 返回体 |
| `trace_{init,ss}_<seq>.bin` | QTRB v2 trace（qtrace 格式） |

## 已验证的数字（c922 client）

- `RegisterNatives n=7`，`initNative` 在 ArtMethod data `+0x10`，`ssNative` 同。
- `initNative` 偏移 `0xb33c`，`ssNative` `0xbf14`（模块 `base+off`）。
- ctx 槽表指针在 **`ctx+0x1730`**（不是 v2645 的 `0x16d0`）；ctx 实际大小 ≥ 0x1800。
- ss 完整执行 **28,345,871** 条指令、115,131 次 CALL、103,010 次 RET；
  `End reason=return`（无截断）。
- 槽写入函数：**`0xdcdc`**（`(ctx, field, type, value)`，门控公式与 v2645 的 `sub_d890` 同构）。
  `0xd3e8` 是其上层 helper（写 0x1d/0x17 等）；`0xda84` 是流读取；`0x8ac4` 是 sized free。
- `calls_only` 模式：只记录 CALL/RET（+可选 MEM），不写每指令行；全量 ss 约 1 GB
  （带 strings）。加上 `trace.max_bytes` 可截断记录而继续执行。
- init 异步 replay：29 s；64 MiB cap 下记录 1,954,948 条指令、245 次 CALL、104 次 RET
  （`trunc=1`），其中已含 writer `0xdcdc` 与 helper `0xe748/0xe84c/0xe4a0` 调用。

## 已知问题 / 下一步

1. **init 的 QBDI 结果不能交回**：其 ctx 会导致后续 ss 退化为 5.9 KB（可能与会话
   时间/陈旧判定有关）；因此 init 采用异步 shadow，仅取数据流。
2. **trace 体积**：init 全量 CALL 流 ~2.3 GB（未 cap 时）；默认用 `max_bytes` 截断或
   `calls_only=on`，ss 全量 ~1 GB。长 replay 期间重复发请求会让客户端超时
   （Checker 显示 Unknown），建议 `--only init` 单请求诊断。
3. **拉取**：设备端 `su -c 'base64 file'`，避免 pty CRLF；大文件耗时长。
4. **全量 init**：`trace.max_bytes` 不设（0）即可；`strings=on` 时 replay 会明显变慢
   （每次调用有 process_vm_readv 探测），trace 约 2.4 GB。拉取用流式 base64，
   不要 `capture_output`（会占几 GB 内存）。
5. **per-client offsets**：writer/reader 偏移要按 `sha256(lib)` 建表；
   当前 c922 表见 `offsets/`。
5. **v2（按 Operator 计划）**：Zygisk 形态（进程创建即注入，避免 startService 窗口）；
   离线假 JNIEnv 回放；多线程 trace。

## 目录

```
device/agent.cpp      注入入口：解析配置、找 JavaVM、装 RegisterNatives 槽
device/dgtrace.cpp    ART 边界：方法 swap、参数/ctx/槽落盘、trace 调度
device/util.cpp       SafeRead/SafeStr、/proc/self/maps、dynsym 解析（绕过 .gnu_debugdata）
host/dgtrace.py       doctor/capture/pull
host/analyze.py       QTRB 解析：calls/fieldwrites/records/mem + top targets
offsets/              per-sha256 偏移表
```