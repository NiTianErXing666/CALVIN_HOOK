# HOOK — ARM64 Inline Hook + Java 方法 Hook

Android ARM64 hook 框架，整个库只有 **一个 so**（`libhook.so`）：

- 自研 inline hook 引擎（纯 C++，无外部依赖）
- 基于 LSPlant 的 Java 方法 hook（Xposed 风格 before/after 回调）

## 项目结构

```
app/src/main/
├── cpp/
│   ├── CMakeLists.txt         # 只产出一个 SHARED 目标：libhook.so
│   ├── hook_sdk.map           # 导出符号白名单
│   ├── native-lib.cpp         # JNI_OnLoad、LSPlant 初始化、inline hook 自测
│   ├── hook_sdk/              # ARM64 inline hook 引擎
│   │   ├── include/hook_sdk.h         # 公开 C API
│   │   └── src/
│   │       ├── hook_api.cpp           # HookInstall / HookUninstall / HookResolveSymbol
│   │       ├── relocator.h/cpp        # 指令重定位
│   │       ├── code_writer.h          # 指令编码
│   │       ├── arm64_constants.h
│   │       ├── memory_allocator.h/cpp # 近地址可执行内存池（带锁）
│   │       ├── code_patch.h/cpp       # 目标代码补丁
│   │       ├── memory_map.h/cpp       # /proc/self/maps 查询
│   │       ├── hook_registry.h        # hook 注册表（带锁）
│   │       ├── elf_symbol_resolver.*  # ELF 符号解析（.symtab / .gnu_debugdata / .dynsym）
│   │       └── xz/                    # xz-embedded，解 .gnu_debugdata
│   └── lsplant/               # ART Java 方法 hook（LSPlant，静态链入）
└── java/com/io/hook/
    ├── HookBridge.java        # Java hook 入口
    ├── MethodHook.java        # before/after 回调基类
    ├── MethodReplacement.java # 方法替换
    ├── JavaHookManager.java   # 低层入口（委托给 HookBridge）
    ├── JavaHookTest.java      # Java hook 自测
    └── MainActivity.java      # 自测入口
```

---

## 一、单一 so

构建只产出一个共享库 `libhook.so`，LSPlant、dex_builder、libc++ 全部静态链入，APK 里没有第二个 `.so`（也没有 `libc++_shared.so`）。

| 项 | 值 |
|---|---|
| ABI | `arm64-v8a`（引擎直接生成 AArch64 机器码，`abiFilters` 已限定） |
| strip 后体积 | 约 0.6 MB |
| 导出符号 | 只有 6 个：`JNI_OnLoad`、`HookInstall`、`HookUninstall`、`HookIsHooked`、`HookResolveSymbol`、`HookStrError` |
| `DT_NEEDED` | `liblog` `libandroid` `libdl` `libz` `libm` `libc`（全是系统库） |

导出面由 `hook_sdk.map`（链接器 version script）加 `-fvisibility=hidden` 双重限制，LSPlant / dex_builder / phmap 的内部符号全部是 local。Java 侧的 native 方法在 `JNI_OnLoad` 里用 `RegisterNatives` 注册，不导出任何 `Java_*` 符号。

`JNI_OnLoad` 的行为：

1. 定位 libart.so，初始化 LSPlant（期间会在 libart 的十几个函数上安装 inline hook，这是 Java hook 能长期生效的前提）。
2. 如果宿主带有 `com.io.hook.HookBridge` / `com.io.hook.MainActivity`，注册它们的 native 方法；**没有这两个类也不会加载失败**，此时 so 只走 native API。

检查 APK：

```bash
unzip -l app/build/outputs/apk/release/app-release-unsigned.apk | grep '\.so$'
# 只应有一行：lib/arm64-v8a/libhook.so

llvm-readelf --dyn-syms -W libhook.so | awk '$7!="UND" && $8!=""{print $8}'
```

---

## 二、Inline Hook (hook_sdk)

### C API

```c
#include "hook_sdk.h"

// 安装 hook：对 target 的调用改为执行 replace，参数和返回值不变。
// orig_func 指向原函数的跳板。线程安全。
// 返回 HOOK_OK 或下面的负数错误码。
int HookInstall(void *target, void *replace, void **orig_func);

// 卸载 hook，恢复原指令。
int HookUninstall(void *target);

// target 当前是否被 hook（1 / 0）。
int HookIsHooked(void *target);

// 取模块里的符号地址。module 是 soname（如 "libart.so"），传 NULL 搜全部已加载模块。
// 直接读模块文件的符号表，未导出的符号也能找到。找不到返回 NULL。
void *HookResolveSymbol(const char *module, const char *symbol);

const char *HookStrError(int code);
```

| 错误码 | 含义 |
|---|---|
| `HOOK_ERR_ARG` | 参数为空或未 4 字节对齐 |
| `HOOK_ERR_ALREADY_HOOKED` | 目标已被 hook |
| `HOOK_ERR_NOT_EXECUTABLE` | 目标不在可读可执行的映射里 |
| `HOOK_ERR_UNSUPPORTED` | 指令无法重定位 |
| `HOOK_ERR_ALLOC` | 目标附近放不下跳板 / 跳转桩 |
| `HOOK_ERR_PROTECT` | `mprotect` 失败 |
| `HOOK_ERR_NOT_FOUND` | 卸载一个没被 hook 的目标 |

### 使用示例

```c
#include "hook_sdk.h"

__attribute__((noinline))
int get_secret_value() { return 42; }

int (*orig_get_secret_value)() = NULL;

int fake_get_secret_value() {
    return orig_get_secret_value() + 1000;
}

void install_hook() {
    void *target = (void *)get_secret_value;
    int rc = HookInstall(target, (void *)fake_get_secret_value, (void **)&orig_get_secret_value);
    // rc == HOOK_OK 后，get_secret_value() 返回 1042
}

void remove_hook() {
    HookUninstall((void *)get_secret_value);   // 恢复返回 42
}

// 在别的库里找符号
void *getpid_addr = HookResolveSymbol("libc.so", "getpid");
```

### 工作原理

- **目标处只覆盖一条指令。** 入口被替换成一条 `B`：replacement 在 ±128MB 内直接跳过去；否则跳到目标附近的一个跳转桩（`LDR X17, =replace ; BR X17 ; .quad replace`）。单条 32 位写入天然原子，别的线程不可能看到写了一半的补丁；函数入口之后的字面量池、跳转表也永远不会被覆盖。
- **跳板**（原函数）= 重定位后的第一条指令 + 一条直接 `B` 回到 `target+4`。跳板分配在目标 64MB 以内，所以回跳永远是直接分支：不破坏任何寄存器，也不会通过间接分支落进 BTI 保护的页面中间。
- **指令重定位**覆盖全部 PC 相对指令：`B`、`BL`、`B.cond`、`CBZ/CBNZ`、`TBZ/TBNZ`、`LDR literal`（W / X / LDRSW / S / D / Q，PRFM 当作提示丢弃）、`ADR`、`ADRP`。条件分支在可达范围内用「取反分支 + 直接 `B`」，不占用寄存器；只有 `LDR literal` 和 `ADR(P)` 需要 X17 做中转（函数入口处 X17 本来就是死寄存器）。
- **PAC / BTI**：`paciasp`、`bti c` 这类入口指令原样搬进跳板，跳板页面不受 BTI 约束，签名/认证链路保持不变。
- **线程安全**：注册表和内存池各有一把锁；`*orig_func` 在打补丁之前发布，replacement 一进来就能拿到有效的原函数；卸载后跳板不回收（可能还有线程在里面执行）。
- **权限**：改代码时只临时给页面加 W 位（全程保持可执行），写完恢复成 `/proc/self/maps` 里原来的保护。

---

## 三、Java 方法 Hook (HookBridge + LSPlant)

基于 LSPlant，提供 Xposed 风格的 before/after 回调，支持优先级和同一方法多个回调。

### HookBridge

```java
public final class HookBridge {
    public static MethodHook.Unhook hookMethod(Member method, MethodHook callback);
    public static Set<MethodHook.Unhook> hookAllMethods(Class<?> clazz, String name, MethodHook callback);
    public static Set<MethodHook.Unhook> hookAllConstructors(Class<?> clazz, MethodHook callback);
    public static void unhookMethod(Member method, MethodHook callback);
    public static Object invokeOriginalMethod(Member method, Object thisObj, Object[] args);
    public static boolean isHooked(Member method);
    public static boolean deoptimizeMethod(Member method);
    public static native boolean isInitialized();
}
```

### MethodHook / MethodReplacement

```java
public abstract class MethodHook implements Comparable<MethodHook> {
    public static final int PRIORITY_HIGHEST = 10000;
    public static final int PRIORITY_DEFAULT  = 50;
    public static final int PRIORITY_LOWEST   = -10000;

    protected void before(HookParam param) throws Throwable {}
    protected void after(HookParam param) throws Throwable {}

    public static class HookParam {
        public Member method;
        public Object thisObject;
        public Object[] args;                 // 可修改
        public Object getResult();
        public void setResult(Object result);  // 跳过原方法
        public Throwable getThrowable();
        public void setThrowable(Throwable t); // 让方法抛异常
    }
}

public abstract class MethodReplacement extends MethodHook {
    protected abstract Object replace(HookParam param) throws Throwable;
    public static final MethodReplacement DO_NOTHING;
    public static MethodReplacement returnConstant(Object value);
}
```

### 使用示例

```java
Method target = MainActivity.class.getMethod("computeValue", int.class, int.class);

// before/after：改参数和返回值
MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodHook() {
    @Override
    protected void before(HookParam param) {
        param.args[0] = 100;
        param.args[1] = 200;
    }

    @Override
    protected void after(HookParam param) {
        param.setResult((int) param.getResult() * 5);
    }
});
unhook.unhook();   // 恢复

// 直接替换
HookBridge.hookMethod(target, MethodReplacement.returnConstant(9999));

// 绕过 hook 调原方法
Object result = HookBridge.invokeOriginalMethod(target, null, new Object[]{10, 20});
```

---

## 四、构建

依赖：Android Studio / Gradle 9.4.1（wrapper 自带）、NDK `29.0.14206865`、CMake `4.1.2`、JDK 21、`compileSdk` 36.1。

```bash
./gradlew assembleDebug                       # 调试包
./gradlew assembleRelease                     # release 包（未签名）
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb shell am start -n com.io.hook/.MainActivity
```

`app/build.gradle` 里固定了三样东西，保证产物只有一个 so：`ndk.abiFilters 'arm64-v8a'`、`-DANDROID_STL=c++_static`、`externalNativeBuild.cmake.version '4.1.2'`。

不依赖 Gradle、只编 so：

```bash
cmake -S app/src/main/cpp -B build -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-24 -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

---

## 五、自测

App 有三个按钮：`Run all`、`Inline hook`、`Java hook`，结果同时输出到 logcat（tag `HookDemo`）。也可以不点界面直接跑：

```bash
adb shell am start -n com.io.hook/.MainActivity --ez selftest true
adb logcat -d -s HookDemo:I
```

| 套件 | 覆盖 |
|---|---|
| Inline hook（28 项） | 普通函数、16 参数（含栈传参）、浮点参数、16 字节结构体返回；入口为 ADRP / CBZ / CBNZ / TBZ / B.cond / B / BL / PRFM / LDR W·X·SW·D·S·Q literal；hook 其它库的函数（libc `getpid`）；1GB 外的远目标走跳转桩；带负载 hook/unhook 500 轮；8 线程并发 hook；错误码；重复 hook；符号解析 |
| Java hook（14 项） | before/after 改参数和返回值、invokeOriginalMethod、returnConstant、DO_NOTHING、实例方法 thisObject、hookAllMethods、hookAllConstructors、优先级顺序、部分 unhook、原方法异常、setThrowable、回调抛异常、hook/unhook 200 次、框架方法（`java.lang.Character`） |

实测（2026-11-30，SELinux Enforcing）：

| 设备 | 系统 | debug 包 | release 包 |
|---|---|---|---|
| Pixel 5 | Android 14 | 42/42 | 42/42 |
| 云机 22041211AC (MT6895) | Android 14 / HyperOS | 42/42 | 42/42 |

---

## 六、反检测

| 措施 | 说明 |
|---|---|
| LSPlant 类名混淆 | 生成的类名 `a0`、`a1`…，字段名 `b`，source name 为空 |
| RegisterNatives | 不导出 `Java_com_io_hook_*` 符号 |
| 导出面收口 | dynsym 只有 6 个符号，看不出 LSPlant / dex_builder 的痕迹 |
| 无网络 | 不开端口、不要 `INTERNET` 权限 |

注意：`LSPlant`、`LSPHooker_` 这些**字符串**仍然在 rodata 里（LSPlant 的日志 tag、`ScopedSuspendAll` 的名字、默认值字面量），扫描 so 文件可以看得到。

---

## 七、已知限制

- 只支持 arm64。
- 跳板必须在目标 64MB 以内有可映射的空隙，否则 `HookInstall` 返回 `HOOK_ERR_ALLOC`（不会退化成不安全的写法）。
- 跳板和跳转桩不回收：卸载后如果再次 hook 同一目标会重新分配。
- 没有停止世界的机制。别的线程恰好从函数入口**之后**跳进被覆盖的那一条指令时，会先经过 replacement——这是所有 inline hook 框架共有的限制，所以目标处只覆盖一条指令，把窗口压到最小。
- HookBridge 的回调里不要再次同步调用被 hook 的方法本身，会经过 hook 形成递归；需要调原方法用 `invokeOriginalMethod`。
