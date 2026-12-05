# HOOK — ARM64 Inline Hook + Java 方法 Hook（dex 版 + 无 dex 纯 C++ 版）

Android ARM64 hook 框架，整个库只有 **一个 so**（`libhook.so`）：

- 自研 inline hook 引擎（纯 C++，无外部依赖）
- Java 方法 hook，两种落地方式：
  - **native 引擎（默认，纯 C++）**：不生成、不加载任何 dex，回调用 C++ 写
  - **dex 引擎**（LSPlant 原路线）：Java 侧 `HookBridge` 用的那一套

## 项目结构

```
app/src/main/
├── cpp/
│   ├── CMakeLists.txt         # 只产出一个 SHARED 目标：libhook.so
│   ├── hook_sdk.map           # 导出符号白名单
│   ├── native-lib.cpp         # JNI_OnLoad、inline hook 自测
│   ├── agent_entry.cpp        # hook_agent_main：被注入时的入口（dlopen 不跑 JNI_OnLoad）
│   ├── hook_sdk/              # 引擎
│   │   ├── include/
│   │   │   ├── hook_sdk.h            # 公开 C API：inline hook
│   │   │   └── hook_java.h           # 公开 C++ API：无 dex Java hook
│   │   └── src/
│   │       ├── hook_api.cpp           # HookInstall / HookUninstall / HookResolveSymbol
│   │       ├── relocator.h/cpp        # 指令重定位
│   │       ├── code_writer.h          # 指令编码
│   │       ├── arm64_constants.h
│   │       ├── memory_allocator.h/cpp # 可执行内存池（带锁）
│   │       ├── code_patch.h/cpp       # 目标代码补丁
│   │       ├── memory_map.h/cpp       # /proc/self/maps 查询
│   │       ├── hook_registry.h        # hook 注册表（带锁）
│   │       ├── elf_symbol_resolver.*  # ELF 符号解析
│   │       ├── jni_thunk.h/cpp        # JNI 调用约定 → jvalue[] 的跳板生成器
│   │       ├── java_hook.cpp          # native 引擎：注册表、分派、调原方法
│   │       ├── java_hook_api.cpp      # hook::HookBridge 公开 API、init
│   │       ├── java_hook_stealth.cpp  # 检测面处理（Modifier、堆栈）
│   │       ├── selftest_java_hook*.cpp # native 引擎自测
│   │       └── xz/                    # xz-embedded，解 .gnu_debugdata
│   ├── lsplant/               # ART 集成（LSPlant，静态链入）
│   │   └── art/runtime/trampolines.cxx  # user 构建上定位 ART 的汇编跳板
│   └── injector/              # 注入工具 hook-inject（独立构建，见第八节）
│       ├── remote.h/cpp       # ptrace 远程调用、读对方的 ELF 符号
│       ├── main.cpp           # 命令行
│       ├── probe.cpp          # 测试 payload libprobe.so
│       └── build.sh           # 用 NDK 直接构建
└── java/com/io/hook/
    ├── HookBridge.java        # Java 侧 hook 入口（dex 引擎）
    ├── MethodHook.java / MethodReplacement.java / JavaHookManager.java
    ├── JavaHookTest.java      # dex 引擎自测
    ├── NativeHookTargets.java # native 引擎自测的被测方法
    └── MainActivity.java      # 自测入口
```

离线工具在仓库根的 `tools/` 下（不参与 APK 构建）：

```
tools/sohook/                  # 离线静态 patch：把 inline hook 直接合并进目标 .so（见第九节）
├── src/                       # 主机端 patcher：ELF 手术、静态重定位、payload 布局、handler 构建
├── runtime/                   # 链进目标 .so 的 freestanding runtime（log / resolve / base）
├── test/                      # ARM64 测试库、probe、实机矩阵脚本
└── build.sh                   # 构建 patcher + 测试产物

tools/qtrace/                  # 运行期函数级 trace：QBDI + inline hook（见第十节）
├── device/                    # 注入端 libqtrace.so：entry.S、dispatcher、QBDI VM、QTRB writer
├── host/                      # 主机 CLI：生成配置、注入、解码、xdec tracedb 导出
├── xdec/                      # trace→xdec IL 与 VMP 反虚拟化脚本（qtrace_ir/vmp_handlers/lift_qvm）
├── test/                      # 测试库/probe、真实 app demo、直接线程化的小型 VM
└── unit/, traces/             # 主机单测、样本 trace

tools/xdec/                    # vendored xdec 反编译器（多级 IL / 去虚拟化；含本地 observe --engine 补丁）
```

---

## 一、单一 so

构建只产出一个共享库 `libhook.so`，LSPlant、dex_builder、libc++ 全部静态链入，APK 里没有第二个 `.so`。

| 项 | 值 |
|---|---|
| ABI | `arm64-v8a`（引擎直接生成 AArch64 机器码） |
| strip 后体积 | 约 0.7 MB |
| 导出符号 | `JNI_OnLoad`、6 个 `Hook*` C 函数、`hook::` 命名空间下的 C++ API；其余全部 local |

导出面由 `hook_sdk.map`（链接器 version script）加 `-fvisibility=hidden` 双重限制。Java 侧的 native 方法在 `JNI_OnLoad` 里用 `RegisterNatives` 注册。

`JNI_OnLoad` 做的事：初始化 LSPlant（期间在 libart 的十几个函数上安装 inline hook，这是 Java hook 能长期生效的前提）、启动 native 引擎、安装检测面处理。宿主没有 `com.io.hook.*` 这些类时 so 照常加载，只走 native API；用 `dlopen` 注入的场景则自己调一次 `hook::HookBridge::init(env)`。

检查 APK：

```bash
unzip -l app/build/outputs/apk/release/app-release-unsigned.apk | grep '\.so$'
# 只应有一行：lib/arm64-v8a/libhook.so
```

---

## 二、Inline Hook (hook_sdk)

### C API

```c
#include "hook_sdk.h"

// 安装 hook：对 target 的调用改为执行 replace，参数和返回值不变。
// orig_func 指向原函数的跳板。线程安全。返回 HOOK_OK 或负数错误码。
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
int fake_get_secret_value() { return orig_get_secret_value() + 1000; }

void install_hook() {
    void *target = (void *)get_secret_value;
    int rc = HookInstall(target, (void *)fake_get_secret_value, (void **)&orig_get_secret_value);
    // rc == HOOK_OK 后，get_secret_value() 返回 1042
}

void remove_hook() {
    HookUninstall((void *)get_secret_value);   // 恢复返回 42
}

void *getpid_addr = HookResolveSymbol("libc.so", "getpid");
```

### 工作原理

- **目标处只覆盖一条指令。** 入口被替换成一条 `B`：replacement 在 ±128MB 内直接跳过去，否则跳到目标附近的跳转桩（`LDR X17, =replace ; BR X17 ; .quad replace`）。单条 32 位写入天然原子；入口之后的字面量池、跳转表永远不会被覆盖。
- **跳板**（原函数）= 重定位后的第一条指令 + 一条直接 `B` 回到 `target+4`。跳板优先分配在目标 64MB 以内，回跳永远是直接分支：不破坏寄存器，也不会经间接分支落进 BTI 保护的页面中间。
- **跳板放不下 64MB 内时按级退让**：① 目标 64MB 内（常规）；② 目标 ±128MB 内（单条 `B` 还够得着，跳板自己的回跳也还在范围内，不需要任何中继）；③ 地址空间任意可执行位置 + 目标旁的接力跳板（`LDR X17, =跳板; BR X17`）接过入口的 `B`，此时跳板的回跳改绝对分支（`LDR X17, =target+4; BR X17`）；④ 连接力跳板的那一页都映射不出来时（system_server 里 libart 周围 ±128MB 就是满的），接力跳板放进**可达范围内某个可执行映射末尾的零填充**——段最后一条指令之后的对齐填充，从不被执行、也不被当数据读；只认文件映射（匿名可执行内存多半是 JIT 代码，里面的零是别人的下一段方法）。`*orig_func` 始终指向真跳板。四级都放不下才会 `HOOK_ERR_ALLOC`。
- **指令重定位**覆盖全部 PC 相对指令：`B`、`BL`、`B.cond`、`CBZ/CBNZ`、`TBZ/TBNZ`、`LDR literal`（W / X / LDRSW / S / D / Q，PRFM 当提示丢弃）、`ADR`、`ADRP`。`AL`/`NV` 在 A64 里都是无条件跳转，按 `B` 处理。
- **线程安全**：注册表和内存池各有一把锁；`*orig_func` 在打补丁之前发布；卸载后跳板不回收（可能还有线程在里面执行）。
- **权限**：改代码时只临时给页面加 W 位（全程保持可执行），写完恢复成 maps 里原来的保护。

---

## 三、Java Hook — native 引擎（纯 C++，无 dex）

默认引擎。不需要任何 Java 桥接类，适合只注入一个 so 的场景。

### 工作原理

把目标方法**原地改成 ART 原生方法**：`access_flags` 加 `kAccNative`，`data` 指向运行时生成的 JNI 跳板，入口换成 `art_quick_generic_jni_trampoline`。此后解释器、AOT/JIT、反射三类调用方都按 ART 调 native 方法的标准路径进来——栈帧、GC、`synchronized` 加锁、异常传播全由 ART 自己的 Generic JNI 机制处理，对运行时来说它就是一个合法的 native 方法。原方法用 LSPlant 同款 `ArtMethod` 拷贝做 backup，调原方法就是 `CallNonvirtual*MethodA` / `CallStatic*MethodA`。

跳板按 shorty 生成并缓存：把 JNI ABI 的参数（`x0` = JNIEnv、`x1` = this、整型/引用 `x2–x7`、浮点 `d0–d7`、其余走栈）打包成 `jvalue[]`，交给 C++ 分派；返回值按类型放回 `x0` / `d0`。全程不装箱。

LSPlant 对 libart 的那十几个 hook 全部复用，只替换了"生成 dex hooker 类"那一步。

装 hook 时方法的 shorty、静态/构造函数这些信息直接从 `ArtMethod` 读（`lsplant::GetShorty / GetAccessFlags / DescribeMethod`），不走 Java 反射：装 hook 的过程中不会调用任何 Java 方法，哪怕它就是正在被 hook 的 `getModifiers`。运行时缺这几个符号时才退回反射。

**卸载为什么是两步的。** 经 Generic JNI 进入一个 native 方法的线程，先在 runnable 状态读入口点，`artQuickGenericJniTrampoline` 把它切到 native 状态之后才读 `ArtMethod::data` 并调用。切换点可以被挂起：如果 unhook 恰在这时挂起全部线程并还原方法，线程醒来后进入的就是一个已经不 native 的方法——跳到 `data` 里打包的 code item 偏移，压进去的 JNI 帧属于非 native 方法，下一次走栈（GC、CheckJNI）就 `CHECK(IsNative())`。所以 `unhook()` 只摘回调、抹记录，方法仍然绑在引擎的入口上（此时没有回调，经它进来的调用只是跑一遍原方法）；引擎在两个 trampoline 辅助函数上做了 wrap 来数"还在跳板里的调用"，数到 0 时再在一次 suspend-all 里把 backup 整个拷回去。这一步由一个闲置线程（`HookJanitor`）在后台完成，`unhook()` 自己从不等待。期间再次 `hook()` 同一个方法只是把回调加回去。

**本来就叫 native 的方法**也可以 hook：backup 保留原来的函数指针，`Modifier.isNative()` 如实保持 true，堆栈里也不会多出一帧。

### C++ API

```cpp
#include "hook_java.h"

class MyHook : public hook::MethodHook {
    void before(hook::Param &p) override {
        if (p.argInt(0) == 1) p.setArg(0, 2);
        if (p.argUtf8(1) == "secret") p.skipOriginal();   // 跳过原方法，返回当前结果
    }
    void after(hook::Param &p) override {
        p.setResult(p.resultInt() * 2);
    }
};

hook::HookBridge::init(env);   // JNI_OnLoad 里调过就不用再调；幂等

auto h = hook::HookBridge::hook(env, "android.app.Activity", "onCreate",
                                "(Landroid/os/Bundle;)V", new MyHook());
h.unhook();
```

```cpp
namespace hook {

class MethodHook {            // 调用方拥有对象，必须比 hook 活得久
public:
    int priority = 50;       // 高的先跑 before、后跑 after
    virtual void before(Param &) {}
    virtual void after(Param &) {}
};

class Param {                 // 一次调用，引用只在回调期间有效
public:
    JNIEnv *env;
    jobject thisObject;                         // 静态方法为 null
    bool isStatic();
    void setThisObject(jobject);                // before 里换掉原方法的接收者；传 null 抛 NullPointerException
    size_t argCount();
    const char *shorty();                      // 返回类型 + 各参数类型
    jint argInt(size_t i);  jlong argLong(i);  jboolean argBoolean(i);  jbyte argByte(i);
    jchar argChar(i);      jshort argShort(i); jfloat argFloat(i);     jdouble argDouble(i);
    jobject argObject(i);  jstring argString(i);  std::string argUtf8(i);
    // 下标越界：读返回 0，写无效
    void setArg(size_t i, jint / jlong / jboolean / jbyte / jchar / jshort / jfloat / jdouble / jobject);
    jint resultInt();  jlong resultLong();  ...  jobject resultObject();
    void setResult(jint / jlong / ... / jobject);   // 跳过原方法
    void skipOriginal();
    jthrowable getThrowable();  void setThrowable(jthrowable);
    void setThrowable(const char *class_name, const char *message);
    void clearThrowable();                        // 原方法抛了异常时，吞掉并返回当前结果
};

class Unhook { void unhook() const; bool isHooked() const; bool hasReceiver() const; MethodHook *callback() const; };

class HookBridge {
public:
    struct Options { bool hideFromReflection = true; bool hideFromStackTraces = true; };
    static bool init(JNIEnv *env);                        // 默认选项
    static bool init(JNIEnv *env, const Options &options); // 以第一次调用为准
    static bool isInitialized();
    static Unhook hook(JNIEnv *, jobject method, MethodHook *);
    static Unhook hook(JNIEnv *, jclass clazz, jmethodID method, MethodHook *);
    static Unhook hook(JNIEnv *, jclass clazz, const char *name, const char *signature, MethodHook *);
    static std::vector<Unhook> hookAllMethods(JNIEnv *, jclass clazz, const char *name, MethodHook *);
    static std::vector<Unhook> hookAllConstructors(JNIEnv *, jclass clazz, MethodHook *);
    // 只对这一个实例的调用生效，其它接收者原样走原方法；实例是弱引用，被回收后回调不再触发
    static Unhook hookInstance(JNIEnv *, jobject instance, jmethodID method, MethodHook *);
    static Unhook hookInstance(JNIEnv *, jobject instance, const char *name, const char *signature, MethodHook *);
    static void unhook(JNIEnv *, jobject method, MethodHook *);
    static void unhook(JNIEnv *, jclass clazz, jmethodID method, MethodHook *);
    static bool isHooked(JNIEnv *, jobject method);
    static bool isHooked(JNIEnv *, jclass clazz, jmethodID method);
    static bool deoptimize(JNIEnv *, jobject method);
    static bool deoptimize(JNIEnv *, jclass clazz, jmethodID method);
    static jvalue invokeOriginal(JNIEnv *, jobject method, jobject thiz, const jvalue *args);
    static jvalue invokeOriginal(JNIEnv *, jclass clazz, jmethodID method, jobject thiz, const jvalue *args);
};

}  // namespace hook
```

语义和 Java 版一致：before 里 `setResult` / `setThrowable` 会跳过原方法和低优先级的 before；before 抛异常的回调被跳过；after 抛异常的回调不改变结果；原方法抛的异常默认继续抛，after 里可以 `clearThrowable()`。

围绕 `this` 的三件事：

```cpp
// 1. thisObject 在 before / after 里都能用：读字段、调方法
struct Log : hook::MethodHook {
    void before(hook::Param &p) override {
        jclass c = p.env->GetObjectClass(p.thisObject);
        jfieldID id = p.env->GetFieldID(c, "tag", "I");
        tag = p.env->GetIntField(p.thisObject, id);
    }
    int tag = 0;
};

// 2. 只 hook 一个实例：别的 View 的 onClick 不经过回调
hook::HookBridge::hookInstance(env, some_view, "setOnClickListener",
                               "(Landroid/view/View$OnClickListener;)V", new ClickLog());

// 3. 把这次调用转给另一个对象：原方法在 other 上执行，结果也是 other 的
struct Redirect : hook::MethodHook {
    void before(hook::Param &p) override { p.setThisObject(other); }
};
```

实例 hook 和类级 hook 可以同时挂在同一个方法上，按优先级一起排序；实例 hook 按调用进来的接收者匹配，和前面回调有没有改过 `thisObject` 无关。

### 约定

- `init()` 要在 `JNI_OnLoad` 里、或在**没有 Java 调用帧的 native 线程**上调：LSPlant 要读隐藏成员，只有这两种上下文允许。之后 `hook()` 可以在任意线程调。
- hook 隐藏方法时同样要求当时的 JNI 调用上下文是可信的。
- 不支持抽象方法、接口 default 方法、Proxy 方法。
- 一个方法超过 40 个参数时 `hook()` 失败。
- `hookInstance` 只接受非静态、非构造函数的方法；`setThisObject` 对静态调用无效。
- `unhook()` 立即返回，不等正在执行的回调；方法真正还原在最后一个还在 JNI 跳板里的调用离开之后，由后台线程完成。所以 `unhook()` 之后紧接着 `Modifier.isNative()` 也不会露馅（检测面处理覆盖到还原为止），但 `unhook()` 里**不能**释放 `MethodHook` 对象——正在跑的回调可能还在用它，要确认没有回调在执行再释放。
- `HookJanitor` 线程只在第一次有方法需要在后台还原时才创建，之后一直闲置等条件变量。
- 检测面默认自动处理（`Options` 可关）：`Modifier.isNative()` 对被 hook 的方法保持 false，`toString()` 不露 native；堆栈里被 hook 方法的帧不再显示成 `Native Method`——原方法正在执行时那一帧直接去掉（原方法自己的帧带着真实行号），在回调里取的堆栈则改写成普通代码的样子。已知的残留：JVMTI、调试器、ANR trace 里仍然看得到 native。

---

## 四、Java Hook — dex 引擎（HookBridge + LSPlant）

Java 侧 `HookBridge.hookMethod(...)` 走这条路线（LSPlant 原实现），API 没变：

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

`MethodHook` / `MethodReplacement` 的用法见源码注释；示例：

```java
Method target = MainActivity.class.getMethod("computeValue", int.class, int.class);

MethodHook.Unhook unhook = HookBridge.hookMethod(target, new MethodHook() {
    @Override protected void before(HookParam param) { param.args[0] = 100; param.args[1] = 200; }
    @Override protected void after(HookParam param)  { param.setResult((int) param.getResult() * 5); }
});
unhook.unhook();

HookBridge.hookMethod(target, MethodReplacement.returnConstant(9999));
Object result = HookBridge.invokeOriginalMethod(target, null, new Object[]{10, 20});
```

---

## 五、构建

依赖：Gradle 9.4.1（wrapper 自带）、NDK `29.0.14206865`、CMake `4.1.2`、JDK 21、`compileSdk` 36.1。

```bash
ANDROID_HOME=~/Android/Sdk bash ./gradlew assembleDebug     # gradlew 没有执行位，用 bash 跑
ANDROID_HOME=~/Android/Sdk bash ./gradlew assembleRelease   # 未签名
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb shell am start -n com.io.hook/.MainActivity
```

`app/build.gradle` 里固定了三样东西，保证产物只有一个 so：`ndk.abiFilters 'arm64-v8a'`、`-DANDROID_STL=c++_static`、`externalNativeBuild.cmake.version '4.1.2'`。

把引擎当依赖用在别的工程里（比如自己的 payload）：引擎和 LSPlant 定义在 `app/src/main/cpp/hook_sdk.cmake` 里，包含它然后链接两个静态目标即可。`project()` 要同时开 C 和 C++（LSPlant 的 dex 构建器要 C）：

```cmake
cmake_minimum_required(VERSION 3.22)
project(my_payload LANGUAGES C CXX)
include(<CALVIN_HOOK>/app/src/main/cpp/hook_sdk.cmake)
add_library(my_payload SHARED payload.cpp)
target_link_libraries(my_payload PRIVATE hook_sdk lsplant log android dl)
```

不依赖 Gradle、只编 so：

```bash
cmake -S app/src/main/cpp -B build -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-24 -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

---

## 六、自测

App 有四个按钮：`Run all`、`Inline hook`、`Java hook`（dex 引擎）、`C++ native`（native 引擎）。结果同时输出到 logcat（tag `HookDemo`）。不点界面直接跑：

```bash
adb shell am start -n com.io.hook/.MainActivity --ez selftest true
adb logcat -d -s HookDemo:I
```

| 套件 | 覆盖 |
|---|---|
| Inline hook（31 项） | 普通函数、16 参数、浮点参数、结构体返回；入口为 ADRP / CBZ / CBNZ / TBZ / B.cond / B / BL / PRFM / LDR 各宽度 literal；hook libc `getpid`；1GB 外远目标走跳转桩；±64MB 窗口占满时跳板落到 127MB（±128MB 直达）；远回跳用绝对分支；±136MB 都占满时接力跳板落在页尾零填充里、跳板落到 5GB 外；带负载 hook/unhook 500 轮；8 线程并发；错误码；符号解析 |
| Java hook · dex 引擎（14 项） | before/after、invokeOriginal、returnConstant、hookAllMethods、hookAllConstructors、优先级、异常、hook/unhook 200 次、框架方法 |
| Java hook · native 引擎（36 项） | 静态/实例/构造函数；15 个混合参数（整型与浮点寄存器溢出到栈）；全部返回类型；String/Object；void；异常重抛与吞掉；setThrowable；synchronized；invokeOriginal；hookAllMethods；`Method.invoke`；优先级；回调抛 C++ 异常；回调里自我 unhook；hook/unhook 100 次；`Modifier.isNative()`；原方法内和回调内的堆栈；deoptimize；实例 hook（只对自己的接收者触发、按名字、和类级 hook 共存、接收者被回收后仍可 unhook）；`setThisObject`（转给另一个对象、传 null 抛 NPE）；`thisObject` 在 before/after 里可用、`isStatic()`；参数越界读写；hook 本来就 native 的方法（原函数可达、native 标志保持、堆栈不多帧）；4 线程边调边 hook/unhook 30 轮；压测之后方法恢复成普通 Java 方法 |

实测（2026-12-01，SELinux Enforcing）：

| 设备 | 系统 | debug 包 | release 包 |
|---|---|---|---|
| Pixel 5 | Android 14 | 81/81 | 81/81 |
| 云机 22041211AC (MT6895) | Android 14 / HyperOS | 81/81 | 81/81 |
| RK3588 | Android 14 | 81/81 | 81/81 |

---

## 七、反检测

| 措施 | 说明 |
|---|---|
| native 引擎不留 dex 痕迹 | 没有新 ClassLoader、没有新 dex 文件，ClassLoader 枚举 / DexFile cookie / JVMTI ClassFileLoadHook 都看不到 |
| Modifier / toString | 被 hook 的方法 `Modifier.isNative()` 仍是 false |
| 堆栈 | 被 hook 方法的帧不再显示成 `Native Method` |
| LSPlant 类名混淆 | dex 引擎生成的类名 `a0`、`a1`…，字段名 `b`，source name 为空 |
| RegisterNatives | 不导出 `Java_com_io_hook_*` 符号 |
| 导出面收口 | dynsym 里只有公开 API，看不出 LSPlant / dex_builder 的痕迹 |
| 无网络 | 不开端口、不要 `INTERNET` 权限 |

注意：`LSPlant`、`LSPHooker_` 这些**字符串**仍然在 rodata 里（LSPlant 的日志 tag、默认值字面量），扫描 so 文件可以看得到。

---

## 八、注入工具 (hook-inject)

`injector/` 是一个独立的小工具，照 frida-inject 的路子把一个 so 送进正在运行的进程并调用它的导出函数。静态链接的 arm64 可执行文件，不依赖 frida，不开端口。

### 构建

```bash
bash app/src/main/cpp/injector/build.sh
# 产物：injector/.build/hook-inject、injector/.build/libprobe.so
```

用的是和 App 相同的 NDK 29.0.14206865 / CMake 4.1.2（`build.sh` 里写死，可用 `ANDROID_HOME` 改 SDK 路径）。

### 用法

```bash
adb push app/src/main/cpp/injector/.build/hook-inject app/src/main/cpp/injector/.build/libprobe.so libhook.so /data/local/tmp/
adb shell chmod 755 /data/local/tmp/hook-inject
adb shell /data/local/tmp/hook-inject --ps
adb shell /data/local/tmp/hook-inject -n com.example.app                      # 注入 libhook.so 并调 hook_agent_main
adb shell /data/local/tmp/hook-inject -p 1234 -l ./libprobe.so -e probe_main   # 换 payload、换入口
adb shell /data/local/tmp/hook-inject -f com.example.app                      # 拉起 App 再注入
adb logcat -d -s HookAgent HookProbe
```

| 选项 | 说明 |
|---|---|
| `-p, --pid PID` | 目标进程 |
| `-n, --name NAME` | 按进程名（App 填包名）找，默认取 pid 最小的那个；`--all` 对全部匹配项注入 |
| `-f, --spawn PACKAGE` | 先用 `cmd package resolve-activity` 查到启动 Activity，再 `cmd activity start-activity -n` 拉起，等进程出现再注入；`--proc NAME` 指定实际进程名，`--delay MS` 等它初始化（默认 500） |
| `--wait SECONDS` | 等进程出现的秒数（默认 5，配合 `-n` / `-f`） |
| `-l, --lib PATH` | 要注入的 so，默认 `/data/local/tmp/libhook.so` |
| `-e, --entry SYMBOL` | 加载后调用的导出函数，签名 `void f()`；默认 `hook_agent_main`，填 `-` 不调 |
| `-A, --arg STRING` | 传给入口的第一个参数（目标进程里的 `const char *`，最长 4096 字节）；入口写成 `void f(const char *arg)`。不传时 x0 为 0，`void f()` 的入口照常工作 |
| `-d, --direct` | 走 `dlopen(PATH)`，不走 memfd |
| `-s, --ps` | 列出进程后退出 |
| `-v, --verbose` | 打印各模块基址、函数地址、fd、句柄 |

权限：root（`adb shell`）直接用；非 root 时要与目标同 uid——debuggable 的包可以 `run-as <包名>`，把 `hook-inject` 和 so 拷进包的数据目录再执行：

```bash
adb shell "run-as com.example.app sh -c 'cp /data/local/tmp/hook-inject /data/local/tmp/libprobe.so . && chmod 700 hook-inject && ./hook-inject -p \$(pidof com.example.app) -l ./libprobe.so -e probe_main'"
```

### 工作原理

1. `PTRACE_ATTACH` 主线程（tid = pid），`PTRACE_GETREGSET` 保存寄存器。
2. 从 `/proc/<pid>/maps` 找 `libc.so` 和 `linker64`，用 `process_vm_readv` 读对方的 ELF 头、`PT_DYNAMIC`、`.dynsym`（GNU hash 走最后一条链数符号）。同一个文件可能被映射不止一次——system_server 里 linker64 除了真正加载的那份，还有一份别的组件映射进来的整文件只读副本，按最低地址取会把函数解析到不可执行的页上——所以每个文件偏移 0 的映射都试一遍，取探针函数落在可执行映射里的那个作为基址。`dlopen / dlsym / dlerror / android_dlopen_ext` **不在任何 ELF 的符号表里**：libc 只是引用它们，由 linker 运行时给出；能找到的是 linker 自己导出的 `__loader_android_dlopen_ext / __loader_dlopen / __loader_dlsym / __loader_dlerror`，比公开版多一个 caller 地址参数，传 0 表示默认命名空间。
3. 远程调用：x0–x7 放参数，sp 挪到原 sp 下方 8KB（上面留作参数区），pc 指向函数，`x30 = 0` 当返回陷阱；`PTRACE_CONT` 后轮询 `waitpid`，等到 `SIGSEGV` 且 `pc == 0` 即返回，x0 是返回值；其它信号原样转发，`SIGSEGV` 但 `pc != 0` 说明目标函数里崩了。
4. 送 payload：在目标里 `mmap` 一块内存，用 `process_vm_writev` 把 so 写进去，再让目标自己 `memfd_create(<so 的文件名>)` 并 `write` 进去（所以 `/proc/<pid>/maps` 里能看到 `memfd:libxxx.so`，可以据此判断一个进程有没有被注入过）。全程不经过文件路径；也不重开 `/proc/<pid>/fd/N`——run-as 下重开会被 SELinux 拒。
5. `__loader_android_dlopen_ext(soname, RTLD_NOW, &extinfo, 0)`，`extinfo = { ANDROID_DLEXT_USE_LIBRARY_FD, fd }`：按 fd 加载，不检查命名空间的搜索路径。
6. `__loader_dlsym(handle, entry, 0)` 找入口并调用（有 `--arg` 时字符串先写到目标栈顶的保留区，指针作为 x0 传入），恢复寄存器，`PTRACE_DETACH`。出错时顺手调 `__loader_dlerror` 把 linker 的原话打出来。

### 被注入的一侧

给入口传配置（例如隐藏名单）用 `--arg`：

```bash
hook-inject -p 1234 -l libcalvin_hide.so -e calvin_hide_main --arg 'hide=me.weishu.kernelsu'
```

```cpp
extern "C" __attribute__((visibility("default"))) void calvin_hide_main(const char *arg) {
    // arg 在目标进程里，由注入器事先写好；不要 free，也不要在这次调用结束后继续持有
}
```

别的工程想把自己的 payload 和本库的引擎编成一个 so，不用拷源码，CMake 里 `include(<CALVIN_HOOK>/app/src/main/cpp/hook_sdk.cmake)` 拿到静态目标 `hook_sdk` 和 `lsplant`，链接进自己的 SHARED 目标即可（注入器 `hook-inject` 本身也是这么被别的 App 工程编进去的）。

`libhook.so` 导出 `hook_agent_main`（`agent_entry.cpp`），对应 frida 的 `frida_agent_main`：`dlopen` 不会跑 `JNI_OnLoad`，所以它起一个线程，`HookResolveSymbol("libart.so", "JNI_GetCreatedJavaVMs")` 拿 JavaVM（注入进来的库落在默认命名空间，`dlsym(RTLD_DEFAULT)` 看不见 libart），`AttachCurrentThread` 后 `hook::HookBridge::init(env)`，引擎就绪。日志 tag `HookAgent`（`starting in pid N` / `engine started`），release 包也打印。自己的 so 要接这套流程，照样导出一个 `hook_agent_main` 即可，用 `-e` 可以换成别的名字。

### 实测（2026-12-01，SELinux Enforcing）

| 设备 | 权限 | 结果 |
|---|---|---|
| RK3588（userdebug） | root | `-p` / `-n` / `-f` / `--direct` / `--ps` 都通；libprobe.so 进 launcher3、systemui；libhook.so 拉起 keyattestation 后注入，`engine started` |
| Pixel 5（user，Magisk） | root（`sp -c`） | `-f` 拉起 deviceinfo / keyattestation 后注入 libhook.so，`engine started`；`-n` 注入 systemui 成功；`-n system_server` 注入 libhook.so，LSPlant 对 libart 的全部 hook 装上（靠零填充接力），`engine started`，进程存活 |
| Pixel 5（user） | run-as 同 uid | libprobe.so 进 debug 包 com.io.hook，memfd 路线 |
| 云机 22041211AC（user） | run-as 同 uid | 同上 |

### 限制

- 只劫持主线程；目标在后台被冻结时 `PTRACE_ATTACH` 等不到响应，先用 `-f` 拉到前台。
- `-f` 不是 frida 的 spawn gating：等进程出现再注入，App 开头的代码已经跑过。
- 目标里已经有同名 so 时 linker 直接返回已有句柄，什么也不会发生——往 `com.io.hook` 里再注入 `libhook.so` 就是这种情况，换别的 App 测。
- `--direct` 在 user 构建上对 `/data/local/tmp` 下的 so 会失败（`couldn't map ... Permission denied`，App 不能映射 `shell_data_file`），这就是默认走 memfd 的原因；要用 `--direct` 得把 so 放到目标能读的地方。
- 注入只解决"进去"；进去了要 hook 什么，得自己写在 payload 的入口里。

---

## 九、离线静态 Patch（sohook）

`tools/sohook` 把 inline hook **直接写进目标 `.so` 文件**：产物还是单个 `.so`，`dlopen` 时函数已经是被 hook 的状态。不需要注入器、伴生库，目标进程里不执行任何安装代码。完整文档见 `tools/sohook/README.md`。

```bash
bash tools/sohook/build.sh

# 每一组 --symbol/--vaddr 是一个 hook，后面跟 --handler / --return / --passthrough
tools/sohook/.build-host/sohook patch libfoo.so -o libfoo.so \
    --symbol target_add --handler target_add_hook --source handler.c \
    --symbol target_ret --return 99 \
    --symbol target_debug --passthrough

tools/sohook/.build-host/sohook verify libfoo.so -v
tools/sohook/.build-host/sohook info libfoo.so
```

原理：文件末尾追加 R‑X / R‑W 两个 `PT_LOAD`，程序头表搬进新段并补 `PT_PHDR`；目标入口改成跳 slot gate（slot 存 `dest - gate` 的链接期差值，ASLR 无关）；原指令搬进静态 PIC 重定位的 trampoline；入口补丁按 ±128 MiB 直跳 / 可执行段尾 relay / 3 条 `ADRP/ADD/BR` 三档自动选择。handler 由 NDK clang 按 freestanding PIC 编译，按最终地址链接进同一个 `.so`。RW 段开头的 `SoHookRegistry` 记录每个 hook，`verify`/`info` 读它。

handler 里用 `SOHOOK_ORIGINAL(name, type)` 调原函数、`SOHOOK_LOG` 打 logcat、`sohook_resolve` 解析其它模块的符号。限制：只处理 ELF64/AArch64 `ET_DYN`；handler 不能有 GOT / 静态构造函数 / TLS；输入不能已经 patch 过。

实机验证：`bash tools/sohook/test/run-matrix.sh`（C + C++ handler、多 hook、tier 2/3、裸函数 passthrough），Pixel 5 全绿。

---

## 十、运行期函数级 trace（qtrace）

`tools/qtrace` 用本项目的 inline hook 拦住目标函数（典型是 JNI native），把每一次调用交给 **QBDI** 执行，记录逐条汇编、模块+偏移（可选符号名）、寄存器变化，以及按开关打开的内存读写、BL 参数/RET 字符串和 JNI 参数/返回值。完整文档见 `tools/qtrace/README.md`。

```bash
# QBDI 先构建一次（内含 LLVM）：QBDI/build-android，ndk 29
bash tools/qtrace/build.sh

# 注入真实 app，hook 它的 JNI 函数（默认只记 模块+偏移/汇编/变化寄存器）
tools/qtrace/.build-host/qtrace run --device <serial> --package com.example.app \
    --module libfoo.so --symbol Java_com_example_Foo_bar --sig "(Ljava/lang/String;I)I"

# 需要时再打开可选功能：--mem rw --strings on --symbols on
# （等价于 --set trace.mem=rw 等；--asm off 可再省掉反汇编）

# 复现行为后取回并解码（每线程一个文件，exec-out 取二进制）
tools/qtrace/.build-host/qtrace pull --device <serial> --package com.example.app -o .
tools/qtrace/.build-host/qtrace show qtrace-*.bin            # 人类可读
tools/qtrace/.build-host/qtrace show qtrace-*.bin --jsonl    # jq/脚本
```

入口 thunk 保存 `x0–x8/x18/x29/x30/sp/fpcr/fpsr/q0–q7`，最外层切每线程 dispatch 栈后把现场注入 `GPRState`，`vm.run(trampoline, 真实 LR)`——被 trace 函数跑在自己的真实栈上，栈参数和浮点返回值都保真；重入直接交回 QBDI ExecBroker，不嵌套 `vm.run`。只 instrument 目标模块 + trampoline，它调到的 libc/libart 原生执行。

输出默认 QTRB 紧凑二进制（符号/汇编驻留，比 JSONL 小 3 倍以上）。逐指令路径按 pc 缓存反汇编/符号，记录直接写 1 MiB 的 L1 缓冲（无逐条 malloc、加锁、读时钟），再由独立 flush 线程落盘。默认 `mem=none / strings=off / symbols=off`：Pixel 5 上 400 万条指令 1.51 s（2.65 M insn/s、89 MB/s；旧版默认同负载 5.52 s）。逐指令 1 GB/s 受 QBDI 回调上限（约 200–300 ns/指令）限制做不到，主机侧记录路径本身 2.5–5.3 GB/s；上亿条指令用 `trace.granularity=block`（约 1300 万条指令/秒，轨迹按块集合增长）。字符串探测走 `process_vm_readv`，未映射页返回 EFAULT 而不是在回调里触发 SIGSEGV。

实机验证：`bash tools/qtrace/test/run-device.sh`（10 个原生目标 + 多线程 + bin 解码 + pull 字节一致 + 预算截断 + 注入 settings 的 JNI selftest，45 项全绿）；吞吐用 `bash tools/qtrace/test/bench-device.sh`。真实 app demo 见 `tools/qtrace/test/app`（com.qtrace.demo 每秒做一次环境检测，trace 里能看到 `strcmp("magisk"/"frida"/"TracerPid:")`、`NewStringUTF` 和 `jniret`），样本在 `tools/qtrace/traces/`。

trace 还能接到 [xdec](https://github.com/zhuzhu-Top/xdec)（全量源码 vendored 在 `tools/xdec/`，`bash tools/xdec/build.sh` 构建）：`qtrace export` 生成 tracedb v6（`xdec decompile --engine` 只反编译实际走过的路径），`tools/qtrace/xdec/` 里的脚本把执行指令与 xdec 的 SSA IL 按 PC 对齐、附带寄存器/内存/调用数据流，并从 trace 恢复 VM 的 dispatcher、handler、字节码与执行序列，最后用 `xdec::il::FunctionBuilder` 提升成虚拟 IL、`decompile_from_il` 出 C、`il::Interpreter` 位精确校验。`bash tools/qtrace/xdec/demo-qvm.sh` 用内置的直接线程化 VM 样本离线复现整条链路。

真实 VMP 也实测过：VMPacker 把 22 条 ARM64 指令虚拟化成 505 B 字节码后，xdec 从 trace 还原出字节码解密、逆向 PC 解码和 18 个 handler 函数；amice 的 LLVM 级虚拟化则还原成 `while (true) { switch (op) { ... } }`。详见 `tools/qtrace/xdec/README.md` 第 5 节。

---

## 十一、已知限制

- 只支持 arm64。
- inline hook 的跳板优先放目标 64MB 内；没有空隙时依次退到 ±128MB、任意地址 + 接力跳板、接力跳板放进可执行映射末尾的零填充。都放不下才会 `HOOK_ERR_ALLOC`。入口补丁始终是一条原子写入的 `B`，不做多条指令的内联长跳转。
- 跳板、跳转桩和 native 引擎的 hook 状态都不回收：卸载后再次 hook 同一目标会重新分配。
- 没有停止世界的机制。别的线程恰好从函数入口**之后**跳进被覆盖的那一条指令时会先经过 replacement——所以目标处只覆盖一条指令，把窗口压到最小。
- `deoptimize()` 只对方法自身生效；已经把被 hook 方法内联进去的调用方，要分别 deoptimize 才会走到 hook。
- 在回调里再同步调用被 hook 的方法本身会经过 hook 形成递归；要调原方法用 `invokeOriginal`。
