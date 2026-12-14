# offsets/ — 按模块 sha256 索引的偏移表

DroidGuard 的 VM 包每个版本随机命名、每次升级都重排函数，所以**不要按文件名/大小**
找偏移，按 `sha256(lib<name>.so)`。

已知表：

| sha256 前缀 | 文件 | 来源 | 备注 |
|---|---|---|---|
| `c9228782…` | libdF3C3742283BF.so | GMS 26.46.33 / 4649 client | init 0xb33c / ss 0xbf14；writer 0xdcdc；ctx 表指针 +0x1730 |
| `300eddc7…` | libdF9E877526B21.so | GMS 26.45.31 / 6A92 client | init 0xb3e8 / ss 0xbfd0；writer 0xd890；ctx 表指针 +0x16d0 |

新版本接入流程：

1. `dgtrace capture` 跑一次，`events.jsonl` 的 `module` 事件给出 base/end 与 7 个
   native fnPtr（相对 base 即 JNI 偏移）。
2. `analyze.py` 对 trace 的 `top_targets` 做调用普查，按 arg 形状找 writer
   （field 跨多个 0..255 值、type<8）。
3. 用 xdec 反编译候选函数确认签名（`sub_dcdc(ctx,field,type,value)` 形态）。
4. 把结果写成本目录的 JSON；`analyze.py --writer/--record` 可直接使用。
5. 用 capture 的 `ctx`/`slots` 事件确认槽表指针偏移（自动扫描会报告 `slot_off`）。
