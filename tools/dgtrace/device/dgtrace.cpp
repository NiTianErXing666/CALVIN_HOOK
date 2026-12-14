// dgtrace: DroidGuard init/ss boundary capture.
//
// Design constraints (see docs):
//   * DroidGuard hashes its own .so before the stream gate, so we never patch
//     the module's code. The only code patch is one libart function
//     (JNIEnv::RegisterNatives), outside the module.
//   * initNative/ssNative are intercepted by swapping the ArtMethod data
//     pointer (the JNI entry field at +0x10/+0x18); the module's code is
//     untouched.
//   * No libc hooks. Collection calls are observed later by QBDI, not here.
//
// Output (under g_dir, owned by the GMS uid):
//   dgtrace.log          text log
//   events.jsonl         one JSON object per event
//   init_<seq>_prog.bin  bytecode passed to initNative
//   ctx_<seq>_<phase>.bin / slots_<seq>_<phase>.bin
//   ss_<seq>_ret.bin     byte[] returned by ssNative

#include <android/log.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include "dgtrace.h"
#include "hook_sdk.h"
#include "util.h"

extern "C" int qtrace_run_call(void* fn, const uint64_t gpr[8], const uint64_t* stack_args,
                               int n_stack, int ret_kind, const char* cfg_text,
                               const char* out_override, uint64_t* ret_x0, uint64_t* ret_q0);

namespace dgt {

static std::string ReadTextFile(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return {};
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return out;
}

static bool TraceEnabled() { return g_cfg.mode == "trace"; }

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_log_fd = -1;
static int g_seq = 0;
static std::atomic<int> g_replay_active{0};
static std::string g_log_path;
static std::string g_events_path;

static std::string DirFile(const char* name) { return g_dir + "/" + name; }

void InitLog() {
    g_log_path = DirFile("dgtrace.log");
    g_events_path = DirFile("events.jsonl");
    g_log_fd = open(g_log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
}

void Log(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n > static_cast<int>(sizeof(buf))) n = sizeof(buf);
    __android_log_print(ANDROID_LOG_INFO, "dgtrace", "%s", buf);
    if (g_log_fd < 0) return;
    pthread_mutex_lock(&g_lock);
    char line[1100];
    int m = std::snprintf(line, sizeof(line), "[%llu] %.*s\n",
                          static_cast<unsigned long long>(NowUs()), n, buf);
    if (m > 0) {
        ssize_t w = write(g_log_fd, line, static_cast<size_t>(m));
        (void)w;
    }
    pthread_mutex_unlock(&g_lock);
}

void Event(const std::string& json) {
    if (g_events_path.empty()) return;
    pthread_mutex_lock(&g_lock);
    AppendLine(g_events_path, json);
    pthread_mutex_unlock(&g_lock);
}

// ---------------------------------------------------------------- JNI helpers

static std::string JStr(JNIEnv* e, jstring s) {
    if (s == nullptr) return "";
    const char* p = e->GetStringUTFChars(s, nullptr);
    std::string out = p ? p : "";
    if (p) e->ReleaseStringUTFChars(s, p);
    return out;
}

static std::string ClassName(JNIEnv* e, jobject o) {
    if (o == nullptr) return "null";
    jclass obj_cls = e->GetObjectClass(o);
    jclass class_cls = e->FindClass("java/lang/Class");
    if (obj_cls == nullptr || class_cls == nullptr) {
        if (e->ExceptionCheck()) e->ExceptionClear();
        return "?";
    }
    jmethodID get_name = e->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
    std::string out = "?";
    if (get_name != nullptr) {
        auto name = static_cast<jstring>(e->CallObjectMethod(obj_cls, get_name));
        if (e->ExceptionCheck()) {
            e->ExceptionClear();
        } else if (name != nullptr) {
            out = JStr(e, name);
            e->DeleteLocalRef(name);
        }
    }
    e->DeleteLocalRef(obj_cls);
    e->DeleteLocalRef(class_cls);
    return out;
}

static std::string DescribeValue(JNIEnv* e, jobject v) {
    if (v == nullptr) return "{\"type\":\"null\"}";
    std::string cls = ClassName(e, v);
    if (cls == "java.lang.String") {
        return "{\"type\":\"string\",\"value\":\"" +
               JsonEscape(JStr(e, static_cast<jstring>(v))) + "\"}";
    }
    if (cls == "[I") {
        auto arr = static_cast<jintArray>(v);
        jsize n = e->GetArrayLength(arr);
        std::string vals;
        if (n > 0) {
            jint* p = e->GetIntArrayElements(arr, nullptr);
            if (p != nullptr) {
                for (jsize i = 0; i < n && i < 64; ++i) {
                    if (i) vals += ",";
                    vals += std::to_string(p[i]);
                }
                e->ReleaseIntArrayElements(arr, p, JNI_ABORT);
            }
        }
        return "{\"type\":\"[I\",\"len\":" + std::to_string(n) +
               ",\"value\":[" + vals + "]}";
    }
    if (cls == "[B") {
        return "{\"type\":\"[B\",\"len\":" +
               std::to_string(e->GetArrayLength(static_cast<jbyteArray>(v))) + "}";
    }
    if (cls == "[Ljava.lang.String;") {
        auto arr = static_cast<jobjectArray>(v);
        jsize n = e->GetArrayLength(arr);
        std::string vals;
        for (jsize i = 0; i < n && i < 64; ++i) {
            auto s = static_cast<jstring>(e->GetObjectArrayElement(arr, i));
            if (i) vals += ",";
            vals += "\"" + JsonEscape(JStr(e, s)) + "\"";
            if (s) e->DeleteLocalRef(s);
        }
        return "{\"type\":\"[Ljava.lang.String;\",\"len\":" + std::to_string(n) +
               ",\"value\":[" + vals + "]}";
    }
    return "{\"type\":\"" + JsonEscape(cls) + "\"}";
}

static std::string DumpBundle(JNIEnv* e, jobject b) {
    if (b == nullptr) return "[]";
    jclass bc = e->GetObjectClass(b);
    if (bc == nullptr) return "[]";
    jmethodID key_set = e->GetMethodID(bc, "keySet", "()Ljava/util/Set;");
    jmethodID get = e->GetMethodID(bc, "get", "(Ljava/lang/String;)Ljava/lang/Object;");
    if (key_set == nullptr || get == nullptr) {
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->DeleteLocalRef(bc);
        return "[]";
    }
    auto set = static_cast<jobject>(e->CallObjectMethod(b, key_set));
    if (e->ExceptionCheck() || set == nullptr) {
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->DeleteLocalRef(bc);
        return "[]";
    }
    jclass sc = e->GetObjectClass(set);
    jmethodID iter_m = e->GetMethodID(sc, "iterator", "()Ljava/util/Iterator;");
    auto it = iter_m ? static_cast<jobject>(e->CallObjectMethod(set, iter_m)) : nullptr;
    if (e->ExceptionCheck() || it == nullptr) {
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->DeleteLocalRef(sc);
        e->DeleteLocalRef(set);
        e->DeleteLocalRef(bc);
        return "[]";
    }
    jclass ic = e->GetObjectClass(it);
    jmethodID has_next = e->GetMethodID(ic, "hasNext", "()Z");
    jmethodID next_m = e->GetMethodID(ic, "next", "()Ljava/lang/Object;");
    std::string out = "[";
    bool first = true;
    int guard = 0;
    while (has_next && next_m && guard++ < 128 &&
           e->CallBooleanMethod(it, has_next) == JNI_TRUE) {
        auto key = static_cast<jstring>(e->CallObjectMethod(it, next_m));
        if (e->ExceptionCheck() || key == nullptr) {
            if (e->ExceptionCheck()) e->ExceptionClear();
            if (key) e->DeleteLocalRef(key);
            break;
        }
        jobject val = e->CallObjectMethod(b, get, key);
        if (e->ExceptionCheck()) e->ExceptionClear();
        if (!first) out += ",";
        first = false;
        out += "{\"k\":\"" + JsonEscape(JStr(e, key)) + "\",\"v\":" +
               DescribeValue(e, val) + "}";
        if (val) e->DeleteLocalRef(val);
        e->DeleteLocalRef(key);
    }
    out += "]";
    e->DeleteLocalRef(ic);
    e->DeleteLocalRef(it);
    e->DeleteLocalRef(sc);
    e->DeleteLocalRef(set);
    e->DeleteLocalRef(bc);
    return out;
}

// ---------------------------------------------------------- context probing

struct CtxProbe {
    bool valid = false;
    uint64_t slot_off = 0;   // offset in ctx that holds the msg/slot-table pointer
    uint64_t msg = 0;
};

// Known invariant (v2645): msg = *(u64*)(ctx+0x16d0) and *(u64*)msg == ctx.
// Some builds keep the table pointer at +0x1730; probe both and report which
// one validates instead of trusting a single constant.
static CtxProbe ProbeCtx(uint64_t ctx) {
    CtxProbe out;
    if (ctx < 0x1000) return out;
    const uint64_t cands[] = {0x16d0, 0x1730};
    for (uint64_t off : cands) {
        uint64_t msg = 0;
        if (!SafeRead(ctx + off, &msg, sizeof(msg)) || msg < 0x1000) continue;
        uint64_t back = 0;
        if (!SafeRead(msg, &back, sizeof(back))) continue;
        uint64_t a = back & 0x00FFFFFFFFFFFFFFULL;
        uint64_t b = ctx & 0x00FFFFFFFFFFFFFFULL;
        if (a == b) {
            out.valid = true;
            out.slot_off = off;
            out.msg = msg;
            return out;
        }
    }
    // Layouts differ between VM clients: scan every pointer-sized word in ctx
    // for the invariant *(u64*)p == ctx instead of trusting one constant.
    for (uint64_t off = 0; off + 8 <= 0x1800; off += 8) {
        uint64_t msg = 0;
        if (!SafeRead(ctx + off, &msg, sizeof(msg)) || msg < 0x1000) continue;
        uint64_t back = 0;
        if (!SafeRead(msg, &back, sizeof(back))) continue;
        if ((back & 0x00FFFFFFFFFFFFFFULL) ==
            (ctx & 0x00FFFFFFFFFFFFFFULL)) {
            out.valid = true;
            out.slot_off = off;
            out.msg = msg;
            return out;
        }
    }
    return out;
}

static void DumpCtxAndSlots(uint64_t ctx, int seq, const char* phase) {
    CtxProbe p = ProbeCtx(ctx);
    std::string base = "ctx_" + std::to_string(seq) + "_" + phase;
    std::string ev = "{\"ev\":\"ctx\",\"seq\":" + std::to_string(seq) +
                     ",\"phase\":\"" + phase + "\",\"ctx\":" + JHex(ctx) +
                     ",\"valid\":" + (p.valid ? "true" : "false") +
                     ",\"slot_off\":" + JHex(p.slot_off) + "}";
    Event(ev);
    if (!g_cfg.ctx) return;
    unsigned char buf[0x1800];
    if (SafeRead(ctx, buf, sizeof(buf))) {
        WriteFile(DirFile((base + ".bin").c_str()), buf, sizeof(buf));
    }
    if (p.valid) {
        std::vector<unsigned char> slots(256 * 16);
        if (SafeRead(p.msg, slots.data(), slots.size())) {
            WriteFile(DirFile(("slots_" + std::to_string(seq) + "_" + phase + ".bin").c_str()),
                      slots.data(), slots.size());
        }
    }
}

static void DumpByteArray(JNIEnv* e, jbyteArray arr, const std::string& path,
                          int seq, const char* what) {
    if (arr == nullptr) return;
    jsize n = e->GetArrayLength(arr);
    std::vector<unsigned char> buf(static_cast<size_t>(n));
    if (n > 0) e->GetByteArrayRegion(arr, 0, n, reinterpret_cast<jbyte*>(buf.data()));
    if (e->ExceptionCheck()) e->ExceptionClear();
    WriteFile(path, buf.data(), buf.size());
    Log("%s seq=%d len=%d file=%s", what, seq, static_cast<int>(n), path.c_str());
}

// ------------------------------------------------------------- method swap

using RnFn = jint (*)(JNIEnv*, jclass, const JNINativeMethod*, jint);
using InitFn = jlong (*)(JNIEnv*, jobject, jobject, jstring, jbyteArray, jobject,
                         jobject, jint, jint);
using SsFn = jbyteArray (*)(JNIEnv*, jclass, jlong, jobjectArray, jobject);

static RnFn g_rn_orig = nullptr;
static void** g_rn_slot = nullptr;

// Current protection of the page holding `addr`, so a temporary RW flip can
// put back exactly what was there (the JNIEnv table is R-- on most builds,
// but not guaranteed).
static int PageProt(uintptr_t addr) {
    FILE* f = std::fopen("/proc/self/maps", "r");
    if (f == nullptr) return PROT_READ;
    char line[512];
    int prot = PROT_READ;
    while (std::fgets(line, sizeof(line), f) != nullptr) {
        unsigned long lo = 0, hi = 0;
        char perms[8] = {0};
        if (std::sscanf(line, "%lx-%lx %7s", &lo, &hi, perms) != 3) continue;
        if (addr < lo || addr >= hi) continue;
        prot = 0;
        if (perms[0] == 'r') prot |= PROT_READ;
        if (perms[1] == 'w') prot |= PROT_WRITE;
        if (perms[2] == 'x') prot |= PROT_EXEC;
        break;
    }
    std::fclose(f);
    return prot ? prot : PROT_READ;
}

static void RestoreRnSlot() {
    if (g_rn_slot == nullptr || g_rn_orig == nullptr) return;
    const uintptr_t slot = reinterpret_cast<uintptr_t>(g_rn_slot);
    const int prot = PageProt(slot);
    const uintptr_t page = slot & ~static_cast<uintptr_t>(0xfff);
    const size_t span = slot + sizeof(void*) - page;
    if (mprotect(reinterpret_cast<void*>(page), span, PROT_READ | PROT_WRITE) == 0) {
        *g_rn_slot = reinterpret_cast<void*>(g_rn_orig);
        mprotect(reinterpret_cast<void*>(page), span, prot);
        Log("JNIEnv table slot restored (prot=%d)", prot);
    }
    g_rn_slot = nullptr;
}
static InitFn g_init_orig = nullptr;
static SsFn g_ss_orig = nullptr;
static SsFn g_xss_orig = nullptr;
static void (*g_he_orig)(JNIEnv*, jclass, jlong, jobject) = nullptr;
static void (*g_eh_orig)(JNIEnv*, jclass, jlong) = nullptr;
static jint (*g_lcs_orig)(JNIEnv*, jclass, jlong) = nullptr;
static void (*g_close_orig)(JNIEnv*, jclass, jlong, jobjectArray) = nullptr;

struct InitReplayJob {
    JavaVM* vm = nullptr;
    jobject self = nullptr;
    jobject ctx = nullptr;
    jstring name = nullptr;
    jbyteArray prog = nullptr;
    jobject obj = nullptr;
    jobject bundle = nullptr;
    jint i1 = 0;
    jint i2 = 0;
    int seq = 0;
    char cfg[4096];
    char out[512];
    uint64_t fn = 0;
};

static void* InitReplayThread(void* p) {
    auto* job = static_cast<InitReplayJob*>(p);
    JNIEnv* env = nullptr;
    bool attached = false;
    if (job->vm != nullptr) {
        if (job->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
            if (job->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) env = nullptr;
            else attached = true;
        }
    }
    if (env != nullptr) {
        const uint64_t gpr[8] = {
            reinterpret_cast<uint64_t>(env), reinterpret_cast<uint64_t>(job->self),
            reinterpret_cast<uint64_t>(job->ctx), reinterpret_cast<uint64_t>(job->name),
            reinterpret_cast<uint64_t>(job->prog), reinterpret_cast<uint64_t>(job->obj),
            reinterpret_cast<uint64_t>(job->bundle), static_cast<uint64_t>(job->i1)};
        const uint64_t stack[1] = {static_cast<uint64_t>(job->i2)};
        uint64_t x0 = 0;
        int rc = qtrace_run_call(reinterpret_cast<void*>(job->fn), gpr, stack, 1, 0,
                                 job->cfg, job->out, &x0, nullptr);
        Log("init replay done rc=%d replay_ret=%p file=%s", rc,
            reinterpret_cast<void*>(x0), job->out);
        Event("{\"ev\":\"init_trace\",\"seq\":" + std::to_string(job->seq) +
              ",\"rc\":" + std::to_string(rc) + ",\"replay_ret\":" + JHex(x0) +
              ",\"file\":\"" + JsonEscape(job->out) + "\"}");
        env->DeleteGlobalRef(job->self);
        env->DeleteGlobalRef(job->ctx);
        env->DeleteGlobalRef(job->name);
        env->DeleteGlobalRef(job->prog);
        env->DeleteGlobalRef(job->obj);
        env->DeleteGlobalRef(job->bundle);
        if (attached) job->vm->DetachCurrentThread();
    } else {
        Log("init replay: no JNIEnv");
    }
    g_replay_active.store(0, std::memory_order_release);
    delete job;
    return nullptr;
}

// The VM pointer is resolved once by the agent (see agent.cpp).
extern JavaVM* g_vm;

extern "C" jlong h_init(JNIEnv* e, jobject self, jobject ctx, jstring name,
                        jbyteArray prog, jobject obj, jobject bundle, jint i1, jint i2);
extern "C" jbyteArray h_ss(JNIEnv* e, jclass c, jlong handle, jobjectArray args,
                           jobject bundle);
extern "C" jbyteArray h_xss(JNIEnv* e, jclass c, jlong handle, jobjectArray args,
                            jobject map);
extern "C" void h_he(JNIEnv* e, jclass c, jlong handle, jobject map);
extern "C" void h_eh(JNIEnv* e, jclass c, jlong handle);
extern "C" jint h_lcs(JNIEnv* e, jclass c, jlong handle);
extern "C" void h_close(JNIEnv* e, jclass c, jlong handle, jobjectArray args);

static bool SwapMethod(JNIEnv* e, jclass c, const char* name, const char* sig,
                       void* fn_ptr, void* stub, void** orig) {
    jmethodID mid = e->GetMethodID(c, name, sig);
    if (mid == nullptr) {
        if (e->ExceptionCheck()) e->ExceptionClear();
        mid = e->GetStaticMethodID(c, name, sig);
    }
    if (mid == nullptr) {
        if (e->ExceptionCheck()) e->ExceptionClear();
        Log("swap %s: no jmethodID", name);
        return false;
    }
    for (uintptr_t off : {uintptr_t(0x10), uintptr_t(0x18)}) {
        void** slot = reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(mid) + off);
        if (*slot != fn_ptr) continue;
        *slot = stub;
        *orig = fn_ptr;
        Log("swap %s mid=%p off=0x%zx fn=%p -> %p", name, reinterpret_cast<void*>(mid),
            static_cast<size_t>(off), fn_ptr, stub);
        return true;
    }
    void* at10 = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(mid) + 0x10);
    void* at18 = *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(mid) + 0x18);
    Log("swap %s: entries do not hold %p (10=%p 18=%p)", name, fn_ptr, at10, at18);
    return false;
}

static bool MaybeSwap(JNIEnv* e, jclass c, const JNINativeMethod* m, jint n) {
    bool is_dg = false;
    std::string methods = "[";
    bool first = true;
    for (jint i = 0; i < n; ++i) {
        const char* name = m[i].name ? m[i].name : "";
        if (std::strcmp(name, "initNative") == 0) is_dg = true;
        if (!first) methods += ",";
        first = false;
        methods += "{\"name\":\"" + JsonEscape(name) + "\",\"sig\":\"" +
                   JsonEscape(m[i].signature ? m[i].signature : "") + "\",\"fn\":" +
                   JHex(reinterpret_cast<uint64_t>(m[i].fnPtr)) + "}";
        if (!g_base) {
            uint64_t base = 0, end = 0;
            std::string path;
            if (MapRangeForAddr(reinterpret_cast<uint64_t>(m[i].fnPtr), &base, &end, &path)) {
                g_base = base;
                g_end = end;
                Log("module base=%p end=%p map=%s", reinterpret_cast<void*>(base),
                    reinterpret_cast<void*>(end), path.c_str());
            }
        }
    }
    methods += "]";
    if (!is_dg) return false;

    Event("{\"ev\":\"module\",\"base\":" + JHex(g_base) + ",\"end\":" + JHex(g_end) +
          ",\"methods\":" + methods + "}");
    Log("RegisterNatives from DroidGuard: n=%d base=%p end=%p", static_cast<int>(n),
        reinterpret_cast<void*>(g_base), reinterpret_cast<void*>(g_end));

    if (!g_cfg.swap) {
        Log("swap disabled: methods observed only");
        return true;
    }
    for (jint i = 0; i < n; ++i) {
        const char* name = m[i].name ? m[i].name : "";
        if (std::strcmp(name, "initNative") == 0) {
            SwapMethod(e, c, name, m[i].signature, m[i].fnPtr,
                       reinterpret_cast<void*>(&h_init),
                       reinterpret_cast<void**>(&g_init_orig));
        } else if (std::strcmp(name, "ssNative") == 0) {
            SwapMethod(e, c, name, m[i].signature, m[i].fnPtr,
                       reinterpret_cast<void*>(&h_ss),
                       reinterpret_cast<void**>(&g_ss_orig));
        } else if (std::strcmp(name, "xssNative") == 0) {
            SwapMethod(e, c, name, m[i].signature, m[i].fnPtr,
                       reinterpret_cast<void*>(&h_xss),
                       reinterpret_cast<void**>(&g_xss_orig));
        } else if (std::strcmp(name, "heNative") == 0) {
            SwapMethod(e, c, name, m[i].signature, m[i].fnPtr,
                       reinterpret_cast<void*>(&h_he),
                       reinterpret_cast<void**>(&g_he_orig));
        } else if (std::strcmp(name, "entryHelperNative") == 0) {
            SwapMethod(e, c, name, m[i].signature, m[i].fnPtr,
                       reinterpret_cast<void*>(&h_eh),
                       reinterpret_cast<void**>(&g_eh_orig));
        } else if (std::strcmp(name, "lcsNative") == 0) {
            SwapMethod(e, c, name, m[i].signature, m[i].fnPtr,
                       reinterpret_cast<void*>(&h_lcs),
                       reinterpret_cast<void**>(&g_lcs_orig));
        } else if (std::strcmp(name, "closeNative") == 0) {
            SwapMethod(e, c, name, m[i].signature, m[i].fnPtr,
                       reinterpret_cast<void*>(&h_close),
                       reinterpret_cast<void**>(&g_close_orig));
        }
    }
    return true;
}

static std::atomic<int> g_rn_calls{0};

extern "C" jint jt_RegisterNatives(JNIEnv* e, jclass c, const JNINativeMethod* m, jint n) {
    if (g_rn_orig == nullptr) return JNI_ERR;
    int k = g_rn_calls.fetch_add(1);
    const char* first = (m && n > 0 && m[0].name) ? m[0].name : "?";
    Log("RegisterNatives call #%d n=%d first=%s", k + 1, (int)n, first);
    jint rc = g_rn_orig(e, c, m, n);
    bool is_dg = false;
    if (rc == 0 && m != nullptr && n > 0) is_dg = MaybeSwap(e, c, m, n);
    // Only restore once the DroidGuard registration has been seen. Other
    // manifests (libframework-connectivity-jni etc.) register earlier and
    // must not consume the one-shot patch.
    if (is_dg) RestoreRnSlot();
    return rc;
}

bool InstallArtHooks(JNIEnv* env) {
    void** jt = *reinterpret_cast<void***>(env);
    if (jt == nullptr) return false;
    const int idx = static_cast<int>(
        offsetof(JNINativeInterface, RegisterNatives) / sizeof(void*));
    void* fn = jt[idx];
    if (fn == nullptr) return false;

    // Default: patch the JNIEnv function-table ENTRY (data only). No libart
    // code is patched and no executable trampoline is created; DroidGuard's
    // maps scan sees only the payload's own file-backed mapping, which the
    // noop experiment showed is not itself a trigger.
    if (g_cfg.mode != "hook") {
        g_rn_orig = reinterpret_cast<RnFn>(fn);
        const uintptr_t slot = reinterpret_cast<uintptr_t>(&jt[idx]);
        const int prot = PageProt(slot);
        const uintptr_t page = slot & ~static_cast<uintptr_t>(0xfff);
        const size_t span = slot + sizeof(void*) - page;
        if (mprotect(reinterpret_cast<void*>(page), span,
                     PROT_READ | PROT_WRITE) == 0) {
            jt[idx] = reinterpret_cast<void*>(&jt_RegisterNatives);
            mprotect(reinterpret_cast<void*>(page), span, prot);
            g_rn_slot = &jt[idx];
            Log("JNIEnv table patched: slot=%p was=%p now=%p", reinterpret_cast<void*>(slot),
                fn, reinterpret_cast<void*>(&jt_RegisterNatives));
            return true;
        }
        int err = errno;
        Log("mprotect(table) failed errno=%d; falling back to inline hook", err);
    }
    int rc = HookInstall(fn, reinterpret_cast<void*>(&jt_RegisterNatives),
                         reinterpret_cast<void**>(&g_rn_orig));
    Log("HookInstall(RegisterNatives fn=%p) rc=%d", fn, rc);
    return rc == 0;
}

// -------------------------------------------------------------- interceptors

static std::string KvJson(JNIEnv* e, jobjectArray args, int* count) {
    std::string out = "[";
    int n = args ? e->GetArrayLength(args) : 0;
    *count = n;
    for (int i = 0; i < n; ++i) {
        auto s = static_cast<jstring>(e->GetObjectArrayElement(args, i));
        std::string v = JStr(e, s);
        if (i) out += ",";
        out += "\"" + JsonEscape(v) + "\"";
        if (s) e->DeleteLocalRef(s);
    }
    out += "]";
    return out;
}


extern "C" jlong h_init(JNIEnv* e, jobject self, jobject ctx, jstring name,
                        jbyteArray prog, jobject obj, jobject bundle, jint i1, jint i2) {
    int seq = __atomic_add_fetch(&g_seq, 1, __ATOMIC_SEQ_CST);
    std::string flow = JStr(e, name);
    jsize prog_len = prog ? e->GetArrayLength(prog) : 0;
    std::string prog_file = "init_" + std::to_string(seq) + "_prog.bin";
    if (prog && prog_len > 0) {
        std::vector<unsigned char> buf(static_cast<size_t>(prog_len));
        e->GetByteArrayRegion(prog, 0, prog_len, reinterpret_cast<jbyte*>(buf.data()));
        if (e->ExceptionCheck()) e->ExceptionClear();
        WriteFile(DirFile(prog_file.c_str()), buf.data(), buf.size());
    }
    std::string bundle_json = g_cfg.bundle ? DumpBundle(e, bundle) : "[]";
    Event("{\"ev\":\"init_enter\",\"seq\":" + std::to_string(seq) +
          ",\"ts_us\":" + std::to_string(NowUs()) + ",\"tid\":" +
          std::to_string(Tid()) + ",\"flow\":\"" + JsonEscape(flow) +
          "\",\"prog_len\":" + std::to_string(static_cast<int>(prog_len)) +
          ",\"prog_file\":\"" + prog_file + "\",\"obj\":\"" +
          JsonEscape(ClassName(e, obj)) + "\",\"bundle\":\"" +
          JsonEscape(ClassName(e, bundle)) + "\",\"i1\":" + std::to_string(i1) +
          ",\"i2\":" + std::to_string(i2) + ",\"bundle_kv\":" + bundle_json + "}");
    Log("init enter seq=%d flow=%s prog_len=%d", seq, flow.c_str(),
        static_cast<int>(prog_len));

    // Shadow mode for init: the real call runs natively first (its context is
    // what the rest of the request uses), then the same call is replayed under
    // QBDI for data flow. A replayed init takes ~20 s and its context is NOT
    // handed back: the PI request would see a session that is too old and the
    // subsequent ss returns a short/degraded body (observed 2026-12-10).
    jlong ret = 0;
    if (g_init_orig) {
        ret = g_init_orig(e, self, ctx, name, prog, obj, bundle, i1, i2);
    }
    if (TraceEnabled() && g_cfg.only != "ss" && g_cfg.only != "eh" && g_init_orig != nullptr &&
        g_replay_active.exchange(1, std::memory_order_acq_rel) == 0) {
        // Asynchronous shadow replay: the caller gets the native result now;
        // QBDI re-runs init on a detached thread. A synchronous replay takes
        // ~30 s and the client aborts the request before ss (observed).
        auto* job = new InitReplayJob();
        job->vm = g_vm;
        job->self = self ? e->NewGlobalRef(self) : nullptr;
        job->ctx = ctx ? e->NewGlobalRef(ctx) : nullptr;
        job->name = name ? static_cast<jstring>(e->NewGlobalRef(name)) : nullptr;
        job->prog = prog ? static_cast<jbyteArray>(e->NewGlobalRef(prog)) : nullptr;
        job->obj = obj ? e->NewGlobalRef(obj) : nullptr;
        job->bundle = bundle ? e->NewGlobalRef(bundle) : nullptr;
        job->i1 = i1;
        job->i2 = i2;
        job->seq = seq;
        job->fn = reinterpret_cast<uint64_t>(g_init_orig);
        std::string cfg = ReadTextFile(g_cfg.trace_cfg.empty()
                                           ? (g_dir + "/qtrace.cfg")
                                           : g_cfg.trace_cfg);
        std::snprintf(job->cfg, sizeof(job->cfg), "%s", cfg.c_str());
        std::snprintf(job->out, sizeof(job->out), "%s/trace_init_%d.bin",
                      g_dir.c_str(), seq);
        pthread_t th;
        if (pthread_create(&th, nullptr, InitReplayThread, job) == 0) {
            pthread_detach(th);
            Log("init replay started async seq=%d file=%s", seq, job->out);
        } else {
            Log("init replay thread create failed");
            g_replay_active.store(0, std::memory_order_release);
            delete job;
        }
    }
    Event("{\"ev\":\"init_exit\",\"seq\":" + std::to_string(seq) +
          ",\"ts_us\":" + std::to_string(NowUs()) + ",\"ret\":" + JHex(uint64_t(ret)) +
          "}");
    Log("init exit seq=%d ret=%lld", seq, static_cast<long long>(ret));
    if (g_cfg.ctx) {
        if (ret != 0) DumpCtxAndSlots(static_cast<uint64_t>(ret), seq, "init_ret");
        else if (ctx) DumpCtxAndSlots(reinterpret_cast<uint64_t>(ctx), seq, "init_arg");
    }
    return ret;
}

extern "C" jbyteArray h_ss(JNIEnv* e, jclass c, jlong handle, jobjectArray args,
                           jobject bundle) {
    int seq = __atomic_add_fetch(&g_seq, 1, __ATOMIC_SEQ_CST);
    int n = 0;
    std::string kv = KvJson(e, args, &n);
    std::string bundle_json = g_cfg.bundle ? DumpBundle(e, bundle) : "[]";
    Event("{\"ev\":\"ss_enter\",\"seq\":" + std::to_string(seq) +
          ",\"ts_us\":" + std::to_string(NowUs()) + ",\"tid\":" +
          std::to_string(Tid()) + ",\"handle\":" + JHex(uint64_t(handle)) +
          ",\"kv_n\":" + std::to_string(n) + ",\"kv\":" + kv +
          ",\"bundle\":\"" + JsonEscape(ClassName(e, bundle)) +
          "\",\"bundle_kv\":" + bundle_json + "}");
    Log("ss enter seq=%d handle=%lld kv_n=%d", seq, static_cast<long long>(handle), n);
    if (g_cfg.ctx && handle != 0) {
        DumpCtxAndSlots(static_cast<uint64_t>(handle), seq, "ss_before");
    }

    jbyteArray ret = nullptr;
    if (TraceEnabled() && g_cfg.only != "init" && g_cfg.only != "eh" && g_ss_orig != nullptr) {
        std::string cfg = ReadTextFile(g_cfg.trace_cfg.empty()
                                           ? (g_dir + "/qtrace.cfg")
                                           : g_cfg.trace_cfg);
        const uint64_t gpr[8] = {
            reinterpret_cast<uint64_t>(e), reinterpret_cast<uint64_t>(c),
            static_cast<uint64_t>(handle), reinterpret_cast<uint64_t>(args),
            reinterpret_cast<uint64_t>(bundle), 0, 0, 0};
        std::string out = g_dir + "/trace_ss_" + std::to_string(seq) + ".bin";
        uint64_t x0 = 0;
        int rc = qtrace_run_call(reinterpret_cast<void*>(g_ss_orig), gpr, nullptr, 0,
                                 4 /* kRetObject */, cfg.c_str(), out.c_str(), &x0,
                                 nullptr);
        if (rc == 0) {
            ret = reinterpret_cast<jbyteArray>(x0);
        } else {
            // The traced run never produced a result; run the real call so
            // the request still gets its bytes.
            Log("ss trace failed rc=%d; calling ssNative natively", rc);
            ret = g_ss_orig(e, c, handle, args, bundle);
        }
        Log("ss trace rc=%d ret=%p file=%s", rc, reinterpret_cast<void*>(ret),
            out.c_str());
        Event("{\"ev\":\"ss_trace\",\"seq\":" + std::to_string(seq) +
              ",\"rc\":" + std::to_string(rc) + ",\"file\":\"" + out + "\"}");
    } else if (g_ss_orig) {
        ret = g_ss_orig(e, c, handle, args, bundle);
    }
    jsize ret_len = ret ? e->GetArrayLength(ret) : 0;
    std::string ret_file = "ss_" + std::to_string(seq) + "_ret.bin";
    if (ret) DumpByteArray(e, ret, DirFile(ret_file.c_str()), seq, "ss ret");
    Event("{\"ev\":\"ss_exit\",\"seq\":" + std::to_string(seq) +
          ",\"ts_us\":" + std::to_string(NowUs()) + ",\"ret_len\":" +
          std::to_string(static_cast<int>(ret_len)) + ",\"ret_file\":\"" + ret_file +
          "\"}");
    Log("ss exit seq=%d len=%d", seq, static_cast<int>(ret_len));
    if (g_cfg.ctx && handle != 0) {
        DumpCtxAndSlots(static_cast<uint64_t>(handle), seq, "ss_after");
    }
    return ret;
}

extern "C" jbyteArray h_xss(JNIEnv* e, jclass c, jlong handle, jobjectArray args,
                            jobject map) {
    int seq = __atomic_add_fetch(&g_seq, 1, __ATOMIC_SEQ_CST);
    Log("xss enter seq=%d handle=%lld", seq, static_cast<long long>(handle));
    Event("{\"ev\":\"xss_enter\",\"seq\":" + std::to_string(seq) + "}");
    jbyteArray ret = g_xss_orig ? g_xss_orig(e, c, handle, args, map) : nullptr;
    Log("xss exit seq=%d len=%d", seq, ret ? e->GetArrayLength(ret) : -1);
    return ret;
}

extern "C" void h_he(JNIEnv* e, jclass c, jlong handle, jobject map) {
    int seq = __atomic_add_fetch(&g_seq, 1, __ATOMIC_SEQ_CST);
    Log("he enter seq=%d handle=%lld", seq, static_cast<long long>(handle));
    Event("{\"ev\":\"he_enter\",\"seq\":" + std::to_string(seq) + "}");
    if (g_he_orig) g_he_orig(e, c, handle, map);
}

extern "C" void h_eh(JNIEnv* e, jclass c, jlong handle) {
    int seq = __atomic_add_fetch(&g_seq, 1, __ATOMIC_SEQ_CST);
    Log("entryHelper enter seq=%d handle=%lld", seq, static_cast<long long>(handle));
    Event("{\"ev\":\"entryHelper_enter\",\"seq\":" + std::to_string(seq) + "}");
    if (TraceEnabled() && g_cfg.only != "init" && g_cfg.only != "ss" &&
        g_eh_orig != nullptr) {
        std::string cfg = ReadTextFile(g_cfg.trace_cfg.empty()
                                           ? (g_dir + "/qtrace.cfg")
                                           : g_cfg.trace_cfg);
        const uint64_t gpr[8] = {reinterpret_cast<uint64_t>(e),
                                 reinterpret_cast<uint64_t>(c),
                                 static_cast<uint64_t>(handle), 0, 0, 0, 0, 0};
        std::string out = g_dir + "/trace_eh_" + std::to_string(seq) + ".bin";
        uint64_t x0 = 0;
        int rc = qtrace_run_call(reinterpret_cast<void*>(g_eh_orig), gpr, nullptr, 0,
                                 1 /* kRetVoid */, cfg.c_str(), out.c_str(), &x0,
                                 nullptr);
        Log("entryHelper trace rc=%d file=%s", rc, out.c_str());
        Event("{\"ev\":\"eh_trace\",\"seq\":" + std::to_string(seq) +
              ",\"rc\":" + std::to_string(rc) + ",\"file\":\"" + out + "\"}");
        if (rc == 0) return;
        Log("entryHelper trace failed rc=%d; calling natively", rc);
    }
    if (g_eh_orig) g_eh_orig(e, c, handle);
}

extern "C" jint h_lcs(JNIEnv* e, jclass c, jlong handle) {
    int seq = __atomic_add_fetch(&g_seq, 1, __ATOMIC_SEQ_CST);
    Log("lcs enter seq=%d", seq);
    return g_lcs_orig ? g_lcs_orig(e, c, handle) : 0;
}

extern "C" void h_close(JNIEnv* e, jclass c, jlong handle, jobjectArray args) {
    int seq = __atomic_add_fetch(&g_seq, 1, __ATOMIC_SEQ_CST);
    Log("close enter seq=%d", seq);
    if (g_close_orig) g_close_orig(e, c, handle, args);
}

}  // namespace dgt
