#include <jni.h>

#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "hook_java.h"
#include "hook_sdk.h"
#include "relocator.h"
#include "java_hook_internal.h"
#include "lsplant.hpp"

#include <string>

// selftest_java_hook.cpp
std::string RunJavaHookSelfTest(JNIEnv *env);

#define LOG_TAG "HookDemo"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

// ============================================================
// HookBridge native methods (registered via RegisterNatives)
// ============================================================

// LSPlant keeps its records in plain maps: hook, unhook and lookup are serialized with the
// native engine, which takes the same lock around HookNative and UnHook.
jobject NativeHook(JNIEnv *env, jclass, jobject entry, jobject original, jobject callback) {
    if (!hook::HookBridge::isInitialized()) {
        LOGE("HookBridge.nHook: LSPlant not initialized");
        return nullptr;
    }
    std::lock_guard lock(hook::detail::LsplantMutex());
    return lsplant::Hook(env, original, entry, callback);
}

jboolean NativeUnhook(JNIEnv *env, jclass, jobject target) {
    if (!hook::HookBridge::isInitialized()) return JNI_FALSE;
    std::lock_guard lock(hook::detail::LsplantMutex());
    return lsplant::UnHook(env, target) ? JNI_TRUE : JNI_FALSE;
}

jboolean NativeDeoptimize(JNIEnv *env, jclass, jobject method) {
    if (!hook::HookBridge::isInitialized()) return JNI_FALSE;
    std::lock_guard lock(hook::detail::LsplantMutex());
    return lsplant::Deoptimize(env, method) ? JNI_TRUE : JNI_FALSE;
}

jboolean NativeIsHooked(JNIEnv *env, jclass, jobject method) {
    if (!hook::HookBridge::isInitialized()) return JNI_FALSE;
    std::lock_guard lock(hook::detail::LsplantMutex());
    return lsplant::IsHooked(env, method) ? JNI_TRUE : JNI_FALSE;
}

jboolean NativeIsInitialized(JNIEnv *, jclass) {
    return hook::HookBridge::isInitialized() ? JNI_TRUE : JNI_FALSE;
}

// ============================================================
// Inline hook self-test
//
// Each case hooks a function, checks the replacement, checks the original
// behaviour through the trampoline, unhooks and checks that the original
// behaviour is back.
// ============================================================

struct TestReport {
    int total = 0;
    int passed = 0;
    std::string text;

    void Check(const std::string &name, bool ok, const std::string &detail = {}) {
        total++;
        if (ok) passed++;
        text += ok ? "PASS  " : "FAIL  ";
        text += name;
        if (!detail.empty()) text += "  [" + detail + "]";
        text += "\n";
        LOGI("%s %s %s", ok ? "PASS" : "FAIL", name.c_str(), detail.c_str());
    }
};

// --- Plain compiled functions -------------------------------------------------

volatile int g_secret_value = 42;

__attribute__((noinline)) int TargetSecretValue() { return g_secret_value; }

int (*g_orig_secret_value)() = nullptr;
int HookSecretValue() { return g_orig_secret_value() + 1000; }

__attribute__((noinline)) int TargetSum16(int a1, int a2, int a3, int a4, int a5, int a6, int a7,
                                          int a8, int a9, int a10, int a11, int a12, int a13,
                                          int a14, int a15, int a16) {
    return a1 * 1 + a2 * 2 + a3 * 3 + a4 * 4 + a5 * 5 + a6 * 6 + a7 * 7 + a8 * 8 + a9 * 9 +
           a10 * 10 + a11 * 11 + a12 * 12 + a13 * 13 + a14 * 14 + a15 * 15 + a16 * 16;
}

using Sum16Fn = int (*)(int, int, int, int, int, int, int, int, int, int, int, int, int, int, int,
                        int);
Sum16Fn g_orig_sum16 = nullptr;
int HookSum16(int a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8, int a9, int a10,
              int a11, int a12, int a13, int a14, int a15, int a16) {
    return g_orig_sum16(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15, a16) +
           99999;
}

int ExpectedSum16() {
    return 1 * 1 + 2 * 2 + 3 * 3 + 4 * 4 + 5 * 5 + 6 * 6 + 7 * 7 + 8 * 8 + 9 * 9 + 10 * 10 +
           11 * 11 + 12 * 12 + 13 * 13 + 14 * 14 + 15 * 15 + 16 * 16;
}

// Floating-point arguments live in v0-v7: they must survive the trampoline untouched.
__attribute__((noinline)) double TargetMix(double a, float b, int c, double d) {
    return a * 2 + b + c + d * 3;
}

double (*g_orig_mix)(double, float, int, double) = nullptr;
double HookMix(double a, float b, int c, double d) { return g_orig_mix(a, b, c, d) + 0.5; }

// A 16-byte struct comes back in x0/x1.
struct Pair {
    long a;
    long b;
};

__attribute__((noinline)) Pair TargetPair(long a, long b) { return Pair{a + b, a - b}; }

// --- Functions whose first instruction needs relocation ------------------------

extern "C" {
// Data that the probes below read through PC-relative addressing.
__attribute__((aligned(4096))) int probe_data = 77;

__attribute__((noinline)) int probe_helper(int v) { return v * 3 + 1; }

// Entry is ADRP + :lo12: LDR, the pattern compiled code uses for globals.
// (An ADRP + ADD pair would be relaxed by the assembler into NOP + ADR.)
__attribute__((naked)) int probe_adrp(int v) {
    __asm__ volatile("adrp x8, probe_data\n"
                     "ldr  w0, [x8, :lo12:probe_data]\n"
                     "ret\n");
}

// Entry is LDR (literal), one per operand width. The literals are constants:
// an absolute symbol address in .text would need a text relocation.
__attribute__((naked)) long probe_ldr_x(int v) {
    __asm__ volatile("ldr x0, 1f\n"
                     "ret\n"
                     ".balign 8\n"
                     "1: .quad 0x1122334455667788\n");
}

__attribute__((naked)) int probe_ldr_w(int v) {
    __asm__ volatile("ldr w0, 1f\n"
                     "ret\n"
                     ".balign 8\n"
                     "1: .word 0x12345678\n"
                     ".word 0\n");
}

__attribute__((naked)) long probe_ldrsw(int v) {
    __asm__ volatile("ldrsw x0, 1f\n"
                     "ret\n"
                     ".balign 8\n"
                     "1: .word -12345\n"
                     ".word 0\n");
}

__attribute__((naked)) double probe_ldr_d(int v) {
    __asm__ volatile("ldr d0, 1f\n"
                     "ret\n"
                     ".balign 8\n"
                     "1: .quad 0x4024000000000000\n");  // 10.0
}

__attribute__((naked)) float probe_ldr_s(int v) {
    __asm__ volatile("ldr s0, 1f\n"
                     "ret\n"
                     ".balign 8\n"
                     "1: .word 0x40a00000\n"  // 5.0f
                     ".word 0\n");
}

__attribute__((naked)) int probe_prfm(int v) {
    __asm__ volatile("prfm pldl1keep, 1f\n"
                     "mov w0, #7\n"
                     "ret\n"
                     ".balign 8\n"
                     "1: .quad 0\n");
}

// Entry is a compare-and-branch: both outcomes must stay correct.
__attribute__((naked)) int probe_cbz(int v) {
    __asm__ volatile("cbz w0, 1f\n"
                     "mov w0, #2\n"
                     "ret\n"
                     "1: mov w0, #1\n"
                     "ret\n");
}

__attribute__((naked)) int probe_cbnz(int v) {
    __asm__ volatile("cbnz w0, 1f\n"
                     "mov w0, #2\n"
                     "ret\n"
                     "1: mov w0, #1\n"
                     "ret\n");
}

__attribute__((naked)) int probe_tbz(int v) {
    __asm__ volatile("tbz w0, #0, 1f\n"
                     "mov w0, #2\n"
                     "ret\n"
                     "1: mov w0, #1\n"
                     "ret\n");
}

// B.cond as the entry; `b.al` is deterministic whatever the incoming flags are.
__attribute__((naked)) int probe_bcond(int v) {
    __asm__ volatile("b.al 1f\n"
                     "mov w0, #2\n"
                     "ret\n"
                     "1: mov w0, #1\n"
                     "ret\n");
}

// Entry is BL. Such a function can never return through LR (the BL overwrites
// it before anything could save it), so this probe takes its return address
// from the stack: the caller pushes x30, the callee pops it. That makes the
// relocation observable: if LR were not set to the instruction after the BL,
// the callee would not come back to the pop.
__attribute__((naked)) int probe_bl(int v) {
    __asm__ volatile("bl probe_helper\n"
                     "ldr x30, [sp], #16\n"
                     "ret\n");
}

int (*g_orig_probe_bl)(int) = nullptr;

// Calls probe_bl through its entry point, under the convention above.
__attribute__((naked)) int CallProbeBl(int v) {
    __asm__ volatile("stp x30, xzr, [sp, #-16]!\n"
                     "b probe_bl\n");
}

// Calls the trampoline directly; the callee pops the slot and returns to our caller.
__attribute__((naked)) int CallProbeBlOrig(int v) {
    __asm__ volatile("stp x30, xzr, [sp, #-16]!\n"
                     "adrp x16, g_orig_probe_bl\n"
                     "ldr  x16, [x16, :lo12:g_orig_probe_bl]\n"
                     "br   x16\n");
}

// Replacement for probe_bl: same convention, result + 1000. The slot pushed
// here carries the address of the ADD so the trampoline comes back to it.
__attribute__((naked)) int Hook_probe_bl(int v) {
    __asm__ volatile("adr  x9, 1f\n"
                     "stp  x9, xzr, [sp, #-16]!\n"
                     "adrp x16, g_orig_probe_bl\n"
                     "ldr  x16, [x16, :lo12:g_orig_probe_bl]\n"
                     "blr  x16\n"
                     "1: add w0, w0, #1000\n"
                     "ldr  x30, [sp], #16\n"
                     "ret\n");
}

// Entry is B: a tail call.
__attribute__((naked)) int probe_b(int v) {
    __asm__ volatile("b probe_helper\n");
}
}  // extern "C"

typedef int32_t v4si __attribute__((vector_size(16)));

__attribute__((naked)) v4si probe_ldr_q(int v) {
    __asm__ volatile("ldr q0, 1f\n"
                     "ret\n"
                     ".balign 16\n"
                     "1: .word 1, 2, 3, 4\n");
}

// --- Replacements --------------------------------------------------------------

#define DEFINE_INT_HOOK(name, delta)                                                   \
    int (*g_orig_##name)(int) = nullptr;                                               \
    int Hook_##name(int v) { return g_orig_##name(v) + (delta); }
DEFINE_INT_HOOK(probe_adrp, 100)
DEFINE_INT_HOOK(probe_ldr_w, 1)
DEFINE_INT_HOOK(probe_prfm, 100)
DEFINE_INT_HOOK(probe_cbz, 100)
DEFINE_INT_HOOK(probe_cbnz, 100)
DEFINE_INT_HOOK(probe_tbz, 100)
DEFINE_INT_HOOK(probe_bcond, 100)
DEFINE_INT_HOOK(probe_b, 1000)
#undef DEFINE_INT_HOOK

long (*g_orig_probe_ldr_x)(int) = nullptr;
long Hook_probe_ldr_x(int v) { return g_orig_probe_ldr_x(v) + 16; }

long (*g_orig_probe_ldrsw)(int) = nullptr;
long Hook_probe_ldrsw(int v) { return g_orig_probe_ldrsw(v) + 1; }

double (*g_orig_probe_ldr_d)(int) = nullptr;
double Hook_probe_ldr_d(int v) { return g_orig_probe_ldr_d(v) + 1.0; }

float (*g_orig_probe_ldr_s)(int) = nullptr;
float Hook_probe_ldr_s(int v) { return g_orig_probe_ldr_s(v) + 1.0f; }

v4si (*g_orig_probe_ldr_q)(int) = nullptr;
v4si Hook_probe_ldr_q(int v) { return g_orig_probe_ldr_q(v) + (v4si){1, 1, 1, 1}; }

Pair (*g_orig_pair)(long, long) = nullptr;
Pair HookPair(long a, long b) {
    const Pair r = g_orig_pair(a, b);
    return Pair{r.a * 10, r.b * 10};
}

// --- Targets for the stress and concurrency cases ------------------------------

volatile int g_stress_value = 10;

__attribute__((noinline)) int TargetStress() { return g_stress_value; }
int (*g_orig_stress)() = nullptr;
int HookStress() { return g_orig_stress() + 1; }

int (*g_orig_getpid)() = nullptr;
int HookGetpid() { return g_orig_getpid() + 100000; }

int (*g_orig_far)() = nullptr;
int HookFar() { return g_orig_far() + 100; }

// Eight distinct noinline targets; the concurrency case gives each thread its own.
template <int K>
__attribute__((noinline)) int TargetTpl() {
    return K;
}

int (*g_orig_tpl[8])() = {};

template <int K>
int HookTpl() {
    return g_orig_tpl[K - 1]() + 100;
}

template <int K>
void HookTplRoundTrip(std::atomic<bool> *ok) {
    int (*volatile target)() = TargetTpl<K>;
    if (HookInstall(reinterpret_cast<void *>(TargetTpl<K>), reinterpret_cast<void *>(HookTpl<K>),
                    reinterpret_cast<void **>(&g_orig_tpl[K - 1])) != HOOK_OK) {
        ok->store(false);
        return;
    }
    const bool through_hook = target() == K + 100;
    const int rc = HookUninstall(reinterpret_cast<void *>(TargetTpl<K>));
    if (!through_hook || rc != HOOK_OK || target() != K) ok->store(false);
}

template <size_t... Ks>
void RunConcurrently(std::index_sequence<Ks...>, std::atomic<bool> *ok) {
    std::thread threads[]{std::thread([ok] { HookTplRoundTrip<Ks + 1>(ok); })...};
    for (auto &thread : threads) thread.join();
}

// --- The cases ----------------------------------------------------------------

std::string ToHex(uintptr_t value) {
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "0x%lx", static_cast<unsigned long>(value));
    return buffer;
}

// Hooks `target`, calls it with `arg` and expects `hooked`, checks the
// trampoline against `through_trampoline` and the unhooked value against `original`.
void CheckIntHook(TestReport &report, const char *name, void *target, void *replace, void *orig,
                  int arg, int hooked, int through_trampoline, int original) {
    using Fn = int (*)(int);
    Fn *original_fn = static_cast<Fn *>(orig);
    Fn volatile call = reinterpret_cast<Fn>(target);
    const int rc = HookInstall(target, replace, reinterpret_cast<void **>(original_fn));
    if (rc != HOOK_OK) {
        report.Check(name, false, std::string("install: ") + HookStrError(rc));
        return;
    }
    const bool active = HookIsHooked(target);
    const int got_hooked = call(arg);
    const int got_trampoline = (*original_fn)(arg);
    const int rc_unhook = HookUninstall(target);
    const bool still_hooked = HookIsHooked(target);
    const int got_original = call(arg);

    std::string detail = "hooked=" + std::to_string(got_hooked) + " trampoline=" +
                         std::to_string(got_trampoline) + " restored=" + std::to_string(got_original);
    report.Check(name,
                 active && got_hooked == hooked && got_trampoline == through_trampoline &&
                     rc_unhook == HOOK_OK && !still_hooked && got_original == original,
                 detail);
}

void RunSimpleCases(TestReport &report) {
    {
        int (*volatile target)() = TargetSecretValue;
        const int before = target();
        const int rc = HookInstall(reinterpret_cast<void *>(TargetSecretValue),
                                   reinterpret_cast<void *>(HookSecretValue),
                                   reinterpret_cast<void **>(&g_orig_secret_value));
        const int hooked = rc == HOOK_OK ? target() : -1;
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(TargetSecretValue)) : rc;
        const int restored = target();
        report.Check("simple function", rc == HOOK_OK && before == 42 && hooked == 1042 &&
                                           rc_unhook == HOOK_OK && restored == 42,
                     "before=" + std::to_string(before) + " hooked=" + std::to_string(hooked) +
                         " restored=" + std::to_string(restored));
    }
    {
        Sum16Fn volatile target = TargetSum16;
        const int before = target(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16);
        const int expected = ExpectedSum16();
        const int rc = HookInstall(reinterpret_cast<void *>(TargetSum16),
                                   reinterpret_cast<void *>(HookSum16),
                                   reinterpret_cast<void **>(&g_orig_sum16));
        const int hooked = rc == HOOK_OK ? target(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16) : -1;
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(TargetSum16)) : rc;
        const int restored = target(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16);
        report.Check("16 arguments (8 in registers, 8 on the stack)",
                     rc == HOOK_OK && before == expected && hooked == expected + 99999 &&
                         rc_unhook == HOOK_OK && restored == expected,
                     "before=" + std::to_string(before) + " hooked=" + std::to_string(hooked) +
                         " restored=" + std::to_string(restored));
    }
    {
        using MixFn = double (*)(double, float, int, double);
        MixFn volatile target = TargetMix;
        const double before = target(1.5, 2.25f, 3, 0.5);
        const int rc = HookInstall(reinterpret_cast<void *>(TargetMix), reinterpret_cast<void *>(HookMix),
                                   reinterpret_cast<void **>(&g_orig_mix));
        const double hooked = rc == HOOK_OK ? target(1.5, 2.25f, 3, 0.5) : -1.0;
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(TargetMix)) : rc;
        const double restored = target(1.5, 2.25f, 3, 0.5);
        report.Check("floating-point arguments", rc == HOOK_OK && before == 9.75 && hooked == 10.25 &&
                                                        rc_unhook == HOOK_OK && restored == 9.75,
                     "before=" + std::to_string(before) + " hooked=" + std::to_string(hooked));
    }
}

void RunRelocationCases(TestReport &report) {
#define HOOK_OF(name) reinterpret_cast<void *>(Hook_##name)
    CheckIntHook(report, "entry ADRP", reinterpret_cast<void *>(probe_adrp), HOOK_OF(probe_adrp),
                 &g_orig_probe_adrp, 0, 177, 77, 77);
    CheckIntHook(report, "entry CBZ (taken)", reinterpret_cast<void *>(probe_cbz),
                 HOOK_OF(probe_cbz), &g_orig_probe_cbz, 0, 101, 1, 1);
    CheckIntHook(report, "entry CBZ (not taken)", reinterpret_cast<void *>(probe_cbz),
                 HOOK_OF(probe_cbz), &g_orig_probe_cbz, 5, 102, 2, 2);
    CheckIntHook(report, "entry CBNZ (taken)", reinterpret_cast<void *>(probe_cbnz),
                 HOOK_OF(probe_cbnz), &g_orig_probe_cbnz, 5, 101, 1, 1);
    CheckIntHook(report, "entry CBNZ (not taken)", reinterpret_cast<void *>(probe_cbnz),
                 HOOK_OF(probe_cbnz), &g_orig_probe_cbnz, 0, 102, 2, 2);
    CheckIntHook(report, "entry TBZ (taken)", reinterpret_cast<void *>(probe_tbz), HOOK_OF(probe_tbz),
                 &g_orig_probe_tbz, 2, 101, 1, 1);
    CheckIntHook(report, "entry TBZ (not taken)", reinterpret_cast<void *>(probe_tbz),
                 HOOK_OF(probe_tbz), &g_orig_probe_tbz, 3, 102, 2, 2);
    CheckIntHook(report, "entry B.cond", reinterpret_cast<void *>(probe_bcond),
                 HOOK_OF(probe_bcond), &g_orig_probe_bcond, 0, 101, 1, 1);
    CheckIntHook(report, "entry B (tail call)", reinterpret_cast<void *>(probe_b), HOOK_OF(probe_b),
                 &g_orig_probe_b, 5, 1016, 16, 16);
    CheckIntHook(report, "entry PRFM (literal)", reinterpret_cast<void *>(probe_prfm),
                 HOOK_OF(probe_prfm), &g_orig_probe_prfm, 0, 107, 7, 7);
    CheckIntHook(report, "entry LDR W (literal)", reinterpret_cast<void *>(probe_ldr_w),
                 HOOK_OF(probe_ldr_w), &g_orig_probe_ldr_w, 0, 0x12345679, 0x12345678, 0x12345678);
#undef HOOK_OF

    {
        // probe_bl uses a stack-passed return address (see its definition).
        int (*volatile call)(int) = CallProbeBl;
        int (*volatile call_orig)(int) = CallProbeBlOrig;
        const int before = call(5);
        const int rc = HookInstall(reinterpret_cast<void *>(probe_bl), reinterpret_cast<void *>(Hook_probe_bl),
                                   reinterpret_cast<void **>(&g_orig_probe_bl));
        const int hooked = rc == HOOK_OK ? call(5) : -1;
        const int trampoline = rc == HOOK_OK ? call_orig(5) : -1;
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(probe_bl)) : rc;
        const int restored = call(5);
        report.Check("entry BL", rc == HOOK_OK && before == 16 && hooked == 1016 && trampoline == 16 &&
                                   rc_unhook == HOOK_OK && restored == 16,
                     "before=" + std::to_string(before) + " hooked=" + std::to_string(hooked) +
                         " trampoline=" + std::to_string(trampoline) + " restored=" + std::to_string(restored));
    }

    {
        long (*volatile target)(int) = probe_ldr_x;
        constexpr long kExpected = static_cast<long>(0x1122334455667788LL);
        const int rc = HookInstall(reinterpret_cast<void *>(probe_ldr_x),
                                   reinterpret_cast<void *>(Hook_probe_ldr_x),
                                   reinterpret_cast<void **>(&g_orig_probe_ldr_x));
        const long hooked = rc == HOOK_OK ? target(0) : 0;
        const long trampoline = rc == HOOK_OK ? g_orig_probe_ldr_x(0) : 0;
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(probe_ldr_x)) : rc;
        const long restored = target(0);
        report.Check("entry LDR X (literal)",
                     rc == HOOK_OK && hooked == kExpected + 16 && trampoline == kExpected &&
                         rc_unhook == HOOK_OK && restored == kExpected,
                     "hooked=" + ToHex(static_cast<uintptr_t>(hooked)));
    }
    {
        long (*volatile target)(int) = probe_ldrsw;
        const int rc = HookInstall(reinterpret_cast<void *>(probe_ldrsw),
                                   reinterpret_cast<void *>(Hook_probe_ldrsw),
                                   reinterpret_cast<void **>(&g_orig_probe_ldrsw));
        const long hooked = rc == HOOK_OK ? target(0) : 0;
        const long trampoline = rc == HOOK_OK ? g_orig_probe_ldrsw(0) : 0;
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(probe_ldrsw)) : rc;
        const long restored = target(0);
        report.Check("entry LDRSW (literal)",
                     rc == HOOK_OK && hooked == -12344 && trampoline == -12345 &&
                         rc_unhook == HOOK_OK && restored == -12345,
                     "hooked=" + std::to_string(hooked) + " trampoline=" + std::to_string(trampoline));
    }
    {
        double (*volatile target)(int) = probe_ldr_d;
        const int rc = HookInstall(reinterpret_cast<void *>(probe_ldr_d),
                                   reinterpret_cast<void *>(Hook_probe_ldr_d),
                                   reinterpret_cast<void **>(&g_orig_probe_ldr_d));
        const double hooked = rc == HOOK_OK ? target(0) : 0;
        const double trampoline = rc == HOOK_OK ? g_orig_probe_ldr_d(0) : 0;
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(probe_ldr_d)) : rc;
        const double restored = target(0);
        report.Check("entry LDR D (literal)",
                     rc == HOOK_OK && hooked == 11.0 && trampoline == 10.0 && rc_unhook == HOOK_OK &&
                         restored == 10.0,
                     "hooked=" + std::to_string(hooked) + " trampoline=" + std::to_string(trampoline));
    }
    {
        float (*volatile target)(int) = probe_ldr_s;
        const int rc = HookInstall(reinterpret_cast<void *>(probe_ldr_s),
                                   reinterpret_cast<void *>(Hook_probe_ldr_s),
                                   reinterpret_cast<void **>(&g_orig_probe_ldr_s));
        const float hooked = rc == HOOK_OK ? target(0) : 0;
        const float trampoline = rc == HOOK_OK ? g_orig_probe_ldr_s(0) : 0;
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(probe_ldr_s)) : rc;
        const float restored = target(0);
        report.Check("entry LDR S (literal)",
                     rc == HOOK_OK && hooked == 6.0f && trampoline == 5.0f && rc_unhook == HOOK_OK &&
                         restored == 5.0f,
                     "hooked=" + std::to_string(hooked) + " trampoline=" + std::to_string(trampoline));
    }
    {
        auto volatile target = probe_ldr_q;
        const int rc = HookInstall(reinterpret_cast<void *>(probe_ldr_q),
                                   reinterpret_cast<void *>(Hook_probe_ldr_q),
                                   reinterpret_cast<void **>(&g_orig_probe_ldr_q));
        const v4si hooked = rc == HOOK_OK ? target(0) : (v4si){0, 0, 0, 0};
        const v4si trampoline = rc == HOOK_OK ? g_orig_probe_ldr_q(0) : (v4si){0, 0, 0, 0};
        const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(probe_ldr_q)) : rc;
        const v4si restored = target(0);
        bool ok = rc == HOOK_OK && rc_unhook == HOOK_OK;
        for (int i = 0; i < 4; i++) {
            ok = ok && hooked[i] == i + 2 && trampoline[i] == i + 1 && restored[i] == i + 1;
        }
        report.Check("entry LDR Q (literal)", ok,
                     "hooked=" + std::to_string(hooked[0]) + "," + std::to_string(hooked[1]) + "," +
                         std::to_string(hooked[2]) + "," + std::to_string(hooked[3]));
    }
}

void RunStructCase(TestReport &report) {
    using PairFn = Pair (*)(long, long);
    PairFn volatile target = TargetPair;
    const int rc = HookInstall(reinterpret_cast<void *>(TargetPair), reinterpret_cast<void *>(HookPair),
                               reinterpret_cast<void **>(&g_orig_pair));
    const Pair hooked = rc == HOOK_OK ? target(7, 3) : Pair{-1, -1};
    const Pair trampoline = rc == HOOK_OK ? g_orig_pair(7, 3) : Pair{-1, -1};
    const int rc_unhook = rc == HOOK_OK ? HookUninstall(reinterpret_cast<void *>(TargetPair)) : rc;
    const Pair restored = target(7, 3);
    report.Check("16-byte struct return (x0/x1)",
                 rc == HOOK_OK && hooked.a == 100 && hooked.b == 40 && trampoline.a == 10 &&
                     trampoline.b == 4 && rc_unhook == HOOK_OK && restored.a == 10 && restored.b == 4,
                 "hooked=" + std::to_string(hooked.a) + "," + std::to_string(hooked.b) + " trampoline=" +
                     std::to_string(trampoline.a) + "," + std::to_string(trampoline.b));
}

void RunLibcCase(TestReport &report) {
    // A function in another library, looked up by name like a real client would.
    using Fn = int (*)();
    void *address = HookResolveSymbol("libc.so", "getpid");
    if (!address) {
        report.Check("libc.so getpid", false, "symbol not found");
        return;
    }
    Fn volatile target = reinterpret_cast<Fn>(address);
    const int before = target();
    const int rc = HookInstall(address, reinterpret_cast<void *>(HookGetpid),
                               reinterpret_cast<void **>(&g_orig_getpid));
    const int hooked = rc == HOOK_OK ? target() : -1;
    const int rc_unhook = rc == HOOK_OK ? HookUninstall(address) : rc;
    const int restored = target();
    report.Check("libc.so getpid", rc == HOOK_OK && hooked == before + 100000 && rc_unhook == HOOK_OK &&
                                       restored == before,
                 "before=" + std::to_string(before) + " hooked=" + std::to_string(hooked));
}

// A replacement more than 128MB away cannot be reached by the B written at
// the target, so the engine has to route through a jump stub.
// Builds a function page `distance` bytes above or below `reference` and fills it
// with MOV W0, #7 ; RET. With `file_backed` the page comes from a memfd, the way
// mapped code always does, so its padding counts as a code cave. Null when the
// address cannot be mapped.
void *MapFarFunction(uintptr_t reference, size_t distance, int sign, size_t page_size,
                     bool file_backed, size_t *size_out) {
    for (uintptr_t step = 0; step < 256; step++) {
        const uintptr_t delta = distance + step * page_size;
        const uintptr_t at =
            ((sign == 1 ? reference + delta : reference - delta)) & ~(page_size - 1);
        if (at < page_size) continue;
        void *p = nullptr;
        int fd = -1;
        if (file_backed) {
            fd = static_cast<int>(syscall(SYS_memfd_create, "farfn", 0));
            if (fd < 0) return nullptr;
            if (ftruncate(fd, static_cast<off_t>(page_size)) != 0) {
                close(fd);
                return nullptr;
            }
            // MOV W0, #7 ; RET
            const uint32_t code[] = {0x528000E0, 0xD65F03C0};
            if (write(fd, code, sizeof(code)) != static_cast<ssize_t>(sizeof(code))) {
                close(fd);
                return nullptr;
            }
            p = mmap(reinterpret_cast<void *>(at), page_size, PROT_READ | PROT_EXEC,
                     MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
            close(fd);
        } else {
            p = mmap(reinterpret_cast<void *>(at), page_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p != MAP_FAILED) {
                const uint32_t code[] = {0x528000E0, 0xD65F03C0};
                memcpy(p, code, sizeof(code));
                __builtin___clear_cache(static_cast<char *>(p),
                                        static_cast<char *>(p) + sizeof(code));
            }
        }
        if (p == MAP_FAILED) continue;
        *size_out = page_size;
        return p;
    }
    return nullptr;
}

enum class Fill { None, Window, Reach };

// Case 1: far target, far replacement — a jump stub near the target carries the
// entry across. Case 2: the 64 MB window around the target is claimed, so the
// trampoline lands further out, still within one branch's reach. Case 3: no page
// can be mapped anywhere within reach, so the trampoline goes anywhere and the
// entry's branch lands in the zero padding at the end of the target's own page.
// Each case uses its own page, 1, 2 and 3 GB from the same reference, so the
// allocator blocks of one never fall inside the window of another.
// Case 1: far target, far replacement — a jump stub near the target carries the
// entry across. Case 2: the whole 64 MB window around the target is claimed, so
// the trampoline has to land far away and a relay near the target carries the
// entry over. The two cases use pages 1 GB and 2 GB from the same reference, so
// neither one's allocator blocks fall inside the other one's window.
void RunFarTargetCase(TestReport &report) {
    const size_t page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const uintptr_t reference = reinterpret_cast<uintptr_t>(&TargetSecretValue);
    const uintptr_t replacement = reinterpret_cast<uintptr_t>(&HookFar);

    auto run_case = [&](const char *name, size_t distance, Fill fill) {
        // Slightly wider than the allocator's window, so that window is fully
        // interior-mapped and its edge is not mistaken for a gap.
        constexpr size_t kFill = 68ull << 20;
        constexpr size_t kReachFill = 136ull << 20;
        const size_t fill_bytes = fill == Fill::Reach ? kReachFill : kFill;
        // Address space layouts differ per device and per app build, and a filled
        // window can land on someone else's mapping: walk outwards until one far
        // page comes with the room this case needs.
        for (size_t extra : {0ull, 1ull, 2ull, 3ull, 4ull, 6ull}) {
            for (uintptr_t sign : {1, 2}) {
                size_t far_size = 0;
                void *far = MapFarFunction(reference, distance + extra * (1ull << 30),
                                           static_cast<int>(sign), page_size, fill == Fill::Reach,
                                           &far_size);
                if (!far) continue;
                const uintptr_t target_address = reinterpret_cast<uintptr_t>(far);

                void *window_low = MAP_FAILED;
                void *window_high = MAP_FAILED;
                if (fill != Fill::None) {
                    // Reserved, not committed: no memory is spent on the fill.
                    window_low = mmap(reinterpret_cast<void *>(target_address - fill_bytes), fill_bytes,
                                      PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                                      -1, 0);
                    window_high = mmap(reinterpret_cast<void *>(target_address + page_size),
                                       fill_bytes - page_size, PROT_NONE,
                                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
                    if (window_low == MAP_FAILED || window_high == MAP_FAILED) {
                        if (window_low != MAP_FAILED) munmap(window_low, fill_bytes);
                        if (window_high != MAP_FAILED) munmap(window_high, fill_bytes - page_size);
                        munmap(far, far_size);
                        continue;  // crowded spot: try another one
                    }
                }

                const int64_t gap =
                    static_cast<int64_t>(replacement) - static_cast<int64_t>(target_address);
                const bool out_of_range = gap >= (1 << 27) || gap < -(1 << 27);
                using Fn = int (*)();
                Fn volatile target = reinterpret_cast<Fn>(far);
                const int before = target();
                const int rc = HookInstall(far, reinterpret_cast<void *>(HookFar),
                                           reinterpret_cast<void **>(&g_orig_far));
                const int hooked = rc == HOOK_OK ? target() : -1;
                const int rc_unhook = rc == HOOK_OK ? HookUninstall(far) : rc;
                const int restored = target();
                if (window_low != MAP_FAILED) munmap(window_low, fill_bytes);
                if (window_high != MAP_FAILED) munmap(window_high, fill_bytes - page_size);
                munmap(far, far_size);

                // Where the trampoline had to end up: beyond 64 MB when that window
                // is filled, beyond the reach of a branch when the whole reach is.
                const int64_t trampoline_distance =
                    g_orig_far
                        ? std::abs(static_cast<int64_t>(
                                       reinterpret_cast<uintptr_t>(g_orig_far)) -
                                   static_cast<int64_t>(target_address))
                        : -1;
                const int64_t must_exceed = fill == Fill::Reach ? static_cast<int64_t>(kReachFill - (2ull << 20))
                                      : fill == Fill::Window ? static_cast<int64_t>(64ull << 20)
                                                             : -1;
                const bool placement_checked = trampoline_distance > must_exceed;
                report.Check(name,
                             out_of_range && placement_checked && rc == HOOK_OK && before == 7 &&
                                 hooked == 107 && rc_unhook == HOOK_OK && restored == 7,
                             "distance=" + std::to_string(gap / (1 << 20)) +
                                 "MB trampoline=" + std::to_string(trampoline_distance >> 20) +
                                 "MB rc=" + std::to_string(rc) +
                                 " hooked=" + std::to_string(hooked));
                return;
            }
        }
        report.Check(name, false, "could not map a distant function");
    };

    // A trampoline placed out of its target's reach returns through an absolute
    // branch, so relocation has to emit one instead of failing.
    {
        const uintptr_t origin = reinterpret_cast<uintptr_t>(&TargetSecretValue);
        const uintptr_t dst = origin + (200ull << 20);  // beyond B reach
        const arm64::RelocatedCode code = arm64::RelocateInstructions(origin, 1, dst, origin + 4);
        bool absolute = false;
        std::string words;
        if (code.valid) {
            const auto *w = reinterpret_cast<const uint32_t *>(code.code.data());
            const size_t count = code.code.size() / 4;
            for (size_t i = 0; i < count && i < 10; i++) {
                char text[16];
                snprintf(text, sizeof text, "%08x ", w[i]);
                words += text;
            }
            const uint64_t last =
                *reinterpret_cast<const uint64_t *>(code.code.data() + code.code.size() - 8);
            for (size_t i = 0; i + 1 < count; i++) {
                // LDR X17, =address ; BR X17 (the literal displacement is filled in later)
                const bool ldr_x17 = (w[i] & 0xFF00001Fu) == 0x58000011u;
                if (ldr_x17 && w[i + 1] == 0xD61F0220 && last == origin + 4) {
                    absolute = true;
                    break;
                }
            }
        }
        report.Check("relocation of a far return uses an absolute branch", absolute,
                     "size=" + std::to_string(code.code.size()) + " valid=" +
                         std::to_string(int(code.valid)) + " words=" + words);
    }

    run_case("far target (jump stub)", 1ull << 30, Fill::None);
    run_case("far target with no gap within 64 MB", 2ull << 30, Fill::Window);
    run_case("far target with no page within branch reach (code cave)", 3ull << 30, Fill::Reach);
}

void RunStressCase(TestReport &report) {
    // One thread keeps calling the target while another flips the hook on and
    // off. It must only ever observe the original or the hooked result.
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> bad{0};
    std::atomic<uint64_t> hooked_calls{0};
    int (*volatile target)() = TargetStress;

    std::thread worker([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            const int value = target();
            if (value == 11) {
                hooked_calls.fetch_add(1, std::memory_order_relaxed);
            } else if (value != 10) {
                bad.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });

    constexpr int kRounds = 500;
    int failures = 0;
    for (int i = 0; i < kRounds; i++) {
        if (HookInstall(reinterpret_cast<void *>(TargetStress), reinterpret_cast<void *>(HookStress),
                        reinterpret_cast<void **>(&g_orig_stress)) != HOOK_OK) {
            failures++;
            break;
        }
        if (HookUninstall(reinterpret_cast<void *>(TargetStress)) != HOOK_OK) {
            failures++;
            break;
        }
    }
    stop.store(true);
    worker.join();

    report.Check("hook/unhook under load (500 rounds)",
                 failures == 0 && bad.load() == 0 && hooked_calls.load() > 0,
                 "hooked calls=" + std::to_string(hooked_calls.load()) + " bad=" +
                     std::to_string(bad.load()) + " errors=" + std::to_string(failures));
}

void RunConcurrencyCase(TestReport &report) {
    // Eight threads hook and unhook eight different functions at the same time.
    std::atomic<bool> ok{true};
    RunConcurrently(std::make_index_sequence<8>{}, &ok);
    report.Check("8 threads hooking in parallel", ok.load());
}

void RunErrorCases(TestReport &report) {
    int (*orig)() = nullptr;
    int dummy = 0;
    const int rc_null = HookInstall(nullptr, reinterpret_cast<void *>(HookSecretValue),
                                    reinterpret_cast<void **>(&orig));
    const int rc_data = HookInstall(&dummy, reinterpret_cast<void *>(HookSecretValue),
                                    reinterpret_cast<void **>(&orig));
    const int rc_unhook_unknown = HookUninstall(reinterpret_cast<void *>(&TargetSecretValue));
    const int rc_aligned = HookInstall(reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(&TargetSecretValue) | 2),
                                       reinterpret_cast<void *>(HookSecretValue),
                                       reinterpret_cast<void **>(&orig));
    report.Check("error codes (null / data / unaligned / not hooked)",
                 rc_null == HOOK_ERR_ARG && rc_data == HOOK_ERR_NOT_EXECUTABLE &&
                     rc_aligned == HOOK_ERR_ARG && rc_unhook_unknown == HOOK_ERR_NOT_FOUND,
                 std::string(HookStrError(rc_null)) + " / " + HookStrError(rc_data) + " / " +
                     HookStrError(rc_unhook_unknown));

    void *const target = reinterpret_cast<void *>(TargetSecretValue);
    const int rc_first = HookInstall(target, reinterpret_cast<void *>(HookSecretValue),
                                     reinterpret_cast<void **>(&orig));
    const int rc_again = HookInstall(target, reinterpret_cast<void *>(HookStress),
                                     reinterpret_cast<void **>(&orig));
    const int rc_unhook = HookUninstall(target);
    report.Check("double hook is rejected",
                 rc_first == HOOK_OK && rc_again == HOOK_ERR_ALREADY_HOOKED && rc_unhook == HOOK_OK);
}

void RunSymbolCases(TestReport &report) {
    void *const getpid_address = HookResolveSymbol("libc.so", "getpid");
    void *const malloc_address = HookResolveSymbol(nullptr, "malloc");
    void *const missing = HookResolveSymbol("libc.so", "no_such_symbol_here");
    report.Check("HookResolveSymbol",
                 getpid_address != nullptr && getpid_address == dlsym(RTLD_DEFAULT, "getpid") &&
                     malloc_address == dlsym(RTLD_DEFAULT, "malloc") && missing == nullptr,
                 "getpid=" + ToHex(reinterpret_cast<uintptr_t>(getpid_address)));
    // Informational: libart internals are what LSPlant resolves at init.
    void *const art = HookResolveSymbol("libart.so", "_ZN3art9ArtMethod14RegisterNativeEPKv");
    report.text += "INFO  libart.so ArtMethod::RegisterNative: " + ToHex(reinterpret_cast<uintptr_t>(art)) + "\n";
}

std::string RunInlineTests() {
    TestReport report;
    RunSimpleCases(report);
    RunStructCase(report);
    RunRelocationCases(report);
    RunLibcCase(report);
    RunFarTargetCase(report);
    RunStressCase(report);
    RunConcurrencyCase(report);
    RunErrorCases(report);
    RunSymbolCases(report);

    report.text += "\nInline hook: " + std::to_string(report.passed) + "/" +
                   std::to_string(report.total) + " passed";
    return report.text;
}

// ============================================================
// MainActivity native methods
// ============================================================

jstring NativeRunNativeHookTests(JNIEnv *env, jclass) {
    return env->NewStringUTF(RunJavaHookSelfTest(env).c_str());
}

jstring NativeRunInlineTests(JNIEnv *env, jclass) {
    const std::string report = RunInlineTests();
    return env->NewStringUTF(report.c_str());
}

// ============================================================
// NativeHookTargets native methods (targets of the dex-free engine's self-test)
// ============================================================

jint NativeSum(JNIEnv *, jclass, jint a, jint b) { return a + b + 100; }

// The stack as seen from inside a native method: what the backup of a hooked native
// method looks at when a trace is taken while it runs.
jobjectArray NativeTrace(JNIEnv *env, jclass) {
    jclass throwable_class = env->FindClass("java/lang/Throwable");
    if (!throwable_class) {
        env->ExceptionClear();
        return nullptr;
    }
    const jobject throwable =
        env->NewObject(throwable_class, env->GetMethodID(throwable_class, "<init>", "()V"));
    jobjectArray trace = static_cast<jobjectArray>(env->CallObjectMethod(
        throwable, env->GetMethodID(throwable_class, "getStackTrace", "()[Ljava/lang/StackTraceElement;")));
    env->DeleteLocalRef(throwable);
    env->DeleteLocalRef(throwable_class);
    return trace;
}

// ============================================================
// JNI_OnLoad
// ============================================================

// Registers the native methods of a Java class. The library is also usable
// from native code alone, so a missing class is not an error.
void RegisterNatives(JNIEnv *env, const char *class_name, const JNINativeMethod *methods,
                     jint count) {
    jclass clazz = env->FindClass(class_name);
    if (!clazz) {
        env->ExceptionClear();
        LOGI("%s not present, skipping its native methods", class_name);
        return;
    }
    if (env->RegisterNatives(clazz, methods, count) != JNI_OK || env->ExceptionCheck()) {
        env->ExceptionClear();
        LOGE("RegisterNatives failed for %s", class_name);
    }
    env->DeleteLocalRef(clazz);
}

}  // namespace

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *) {
    JNIEnv *env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;

    // Starts LSPlant (which installs the inline hooks on libart that keep Java hooks
    // alive) and the hooks that hide the native engine from reflection and stack traces.
    if (!hook::HookBridge::init(env)) LOGE("Java hooks are disabled");

    static const JNINativeMethod kBridgeMethods[] = {
        {"nHook", "(Ljava/lang/Object;Ljava/lang/reflect/Member;Ljava/lang/reflect/Method;)Ljava/lang/reflect/Method;",
         reinterpret_cast<void *>(NativeHook)},
        {"nUnhook", "(Ljava/lang/reflect/Member;)Z", reinterpret_cast<void *>(NativeUnhook)},
        {"nDeoptimize", "(Ljava/lang/reflect/Member;)Z", reinterpret_cast<void *>(NativeDeoptimize)},
        {"nIsHooked", "(Ljava/lang/reflect/Member;)Z", reinterpret_cast<void *>(NativeIsHooked)},
        {"isInitialized", "()Z", reinterpret_cast<void *>(NativeIsInitialized)},
    };
    RegisterNatives(env, "com/io/hook/HookBridge", kBridgeMethods,
                    sizeof(kBridgeMethods) / sizeof(kBridgeMethods[0]));

    static const JNINativeMethod kMainMethods[] = {
        {"nativeRunInlineTests", "()Ljava/lang/String;", reinterpret_cast<void *>(NativeRunInlineTests)},
        {"nativeRunNativeHookTests", "()Ljava/lang/String;", reinterpret_cast<void *>(NativeRunNativeHookTests)},
    };
    RegisterNatives(env, "com/io/hook/MainActivity", kMainMethods,
                    sizeof(kMainMethods) / sizeof(kMainMethods[0]));

    static const JNINativeMethod kTargetMethods[] = {
        {"nativeSum", "(II)I", reinterpret_cast<void *>(NativeSum)},
        {"nativeTrace", "()[Ljava/lang/StackTraceElement;", reinterpret_cast<void *>(NativeTrace)},
    };
    RegisterNatives(env, "com/io/hook/NativeHookTargets", kTargetMethods,
                    sizeof(kTargetMethods) / sizeof(kTargetMethods[0]));

    return JNI_VERSION_1_6;
}
