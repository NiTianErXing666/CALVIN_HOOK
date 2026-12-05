# VMP 加固 vs qtrace/xdec 还原

两个真实 VMP 工具的加固步骤与实测结果（2026-12-05）。产物不入库；`traces/` 里保留了
xdec 反编译出的解释器 C（`vmpacker-interp.c`、`amice-interp.c`）。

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

`libvmp_target_base.so` 由 `test/vmp_target.c` 用 NDK clang 编译（见仓库历史）。
产物：22 条 ARM64 → 505 B 字节码，注入 RX 段，token 入口，符号 strip。

复现 trace（设备）：

```bash
# qtrace.cfg: target.module = libvmp_target_packed.so; target.offset = 0x10000
./vmpprobe libvmp_target_packed.so libqtrace.so qtrace.cfg
qtrace export trace.bin -o engine/
xdec decompile libvmp_target_packed.so 0x10000 --engine engine/ -o interp.c
```

结果：38,127 条原生指令（307×）；xdec 还原解释器的解密/派发/handler 表；
`vmp_handlers.py` 恢复 18 个 handler 函数。

## 2. amice（LLVM Pass 指令虚拟化）

<https://github.com/fuqiuluo/amice>（v0.1.6-beta.2，NDK r29 bundle）

```bash
# 解压 amice-android-ndk-r29-linux-x86_64.tar.gz 后
source amice/env.sh
AMICE_VM_VIRTUALIZE=true aarch64-linux-android-clang -shared -fPIC -O2 \
    test/amice_target.c -o libamice_target.so
```

`test/amice_target.c` 的 `amice_mix` 是纯算术（数组/循环形式会被 amice 跳过：
`RUST_LOG=amice=debug` 显示 materialize 失败）。

复现 trace：

```bash
# 先 trace 包装器（target.symbol = amice_mix），再看它调用的 runtime offset
# 然后 target.offset = 0x20dc（本次构建）trace 解释器
./vmpprobe libamice_target.so libqtrace.so qtrace.cfg amice_selftest
qtrace export trace.bin -o engine/
xdec decompile libamice_target.so 0x20dc --engine engine/ -o interp.c
```

结果：5,208 条原生指令（42×）；xdec 输出 65 KB C，含
`while (true) { switch (op) { case 0x0..0x10 } }`；`vmp_handlers.py` 找到
2 个 dispatcher、18 个 handler，仍有 3,329 个 MBA 表达式。

## 注意

- VMP 产物被 strip 后没有符号：用 `target.offset`（`qtrace run --offset`）hook。
- VMPacker 的 token 在 `x16`：tracer 必须捕获/注入 `x9–x17`，否则 VM 返回 0。
- 目前拿到的是"解释器级"恢复（解密、派发、handler 语义）；原始算法还在加密字节码里，
  下一步是把字节码也提升成 `il::Function`（参考 `xdec/lift_qvm.py` 的流程）。
