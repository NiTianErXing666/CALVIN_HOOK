# VMP 加固 vs qtrace/xdec 还原

两个真实 VMP 工具的加固步骤与实测结果（2026-12-05）。产物不入库；`traces/` 里保留了
xdec 反编译出的解释器 C（`vmpacker-interp.c`、`amice-interp.c`）。

两种保护都把原函数换成"几十条指令的包装器 + 模块内的解释器"。所以流程是**只 trace 导出函数
一次**，其余都在主机上：

```bash
python3 ../xdec/pipeline.py vmp-packed.bin --image libvmp_target_packed.so -o out/
```

`out/` 里有 tracedb 引擎、入口和被调函数的反编译、带 IL 的 `trace.ir.json`、`handlers.json`；
输出直接指出包装器和解释器（`vmp_hash` 自身 17 条，100% 的执行在 `0x10000`）。
不需要先 trace 包装器去找解释器偏移、再按偏移上设备抓第二次。

## 1. VMPacker（ARM64 ELF VM 保护）

<https://github.com/LeoChen-CoreMind/VMPacker>

```bash
git clone --depth=1 https://github.com/LeoChen-CoreMind/VMPacker.git
cd VMPacker
# 官方 Makefile 是 Windows/PowerShell 的；Linux 上用 NDK clang 手工做 stub：
NDK=$HOME/Android/Sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64
mkdir -p build/stub
$NDK/bin/clang --target=aarch64-linux-android30 -I stub/linux/arm64 \
    -c -Os -mcmodel=tiny -fno-stack-protector -fno-builtin -nostdlib \
    -march=armv8-a -DVM_INDIRECT_DISPATCH -DVM_FUNC_SPLIT -DVM_TOKEN_ENTRY \
    stub/linux/arm64/vm_interp.c -o build/stub/vm_interp.o
$NDK/bin/ld.lld -T stub/linux/arm64/vm_interp.lds -o build/stub/vm_interp.elf \
    build/stub/vm_interp.o
$NDK/bin/llvm-objcopy -O binary build/stub/vm_interp.elf build/stub/vm_interp_raw.bin
# vm_entry / vm_entry_token / _token_table_va 偏移 (llvm-nm) + raw 组成 cmd/vmpacker/vm_interp.bin
go build -o build/vmpacker ./cmd/vmpacker/

# 基线 + 加固
$NDK/bin/clang --target=aarch64-linux-android30 -shared -fPIC -O2 \
    ../../test/vmp_target.c -o libvmp_target_base.so
build/vmpacker -func vmp_hash -v -o libvmp_target_packed.so libvmp_target_base.so
```

产物：22 条 ARM64 → 505 B 字节码，注入 RX 段，token 入口（token 在 `x16`），符号 strip。

复现 trace（设备）：

```bash
# qtrace.cfg: target.module = libvmp_target_packed.so; target.symbol = vmp_hash
#             trace.out = /data/local/tmp/qtrace-vmp-packed.bin
./vmpprobe libvmp_target_packed.so libqtrace.so qtrace.cfg
.build-host/qtrace pull --dir /data/local/tmp --prefix qtrace-vmp-packed -o .
```

结果：38,127 条原生指令（307×）。`vmp_hash` @`0x4600` 自身 17 条；解释器 `0x10000`
（1 次调用）下挂 18 个 `blr` handler（PUSH_REG 175 次、POP_REG 122 次……）。
xdec 从这一份 trace 反编译的解释器与原先按 offset 抓第二次的结果逐字节一致，
每个 handler 各自反编译成独立函数（`stack[++sp] = regs[operand & 31]` 这样的语义）；
`trace.ir.json` 里 38,110/38,127 行带 IL。

## 2. amice（LLVM Pass 指令虚拟化）

<https://github.com/fuqiuluo/amice>（v0.1.6-beta.2，NDK r29 bundle）

```bash
# 解压 amice-android-ndk-r29-linux-x86_64.tar.gz 后
source amice/env.sh
AMICE_VM_VIRTUALIZE=true aarch64-linux-android-clang -shared -fPIC -O2 \
    test/amice_target.c -o libamice_target.so
```

`test/amice_target.c` 里 `amice_mix` 是纯算术，会被虚拟化；`amice_hash` 是数组/循环形式，
amice 会跳过（`RUST_LOG=amice=debug` 显示 materialize 失败）。

复现 trace（设备）：

```bash
# qtrace.cfg: target.module = libamice_target.so; target.symbol = amice_mix
./vmpprobe libamice_target.so libqtrace.so qtrace.cfg amice_selftest
```

结果（一次构建的实测，偏移随构建变化，pipeline 会报出来）：5,208 条原生指令（42×）。
`amice_mix` @`0x382c` 自身 31 条；VM runtime `0x20dc` 占 99.4%，其下 `0x1f3c/0x1e98/0x2060/0x1fd0`
按嵌套深度列出。xdec 输出 65 KB C，含 `while (true) { switch (op) { case 0x0..0x10 } }`；
10 个 handler 块，仍有 3,329 个 MBA 表达式。

## 注意

- VMP 产物被 strip 后没有符号：导出函数一般还留着（`target.symbol`）；解释器入口靠
  `--calls` 的嵌套 callgraph 按偏移反编译，真要单独 trace 它再用 `target.offset`。
- VMPacker 的 token 在 `x16`：tracer 必须捕获/注入 `x9–x17`，否则 VM 返回 0。
- 目前拿到的是"解释器级 + handler 级"恢复；原始算法还在加密字节码里，下一步是把字节码也
  提升成 `il::Function`（参考 `lift_qvm.py` 的流程，handler 的 IL 已经在 `trace.ir.json` 里）。
