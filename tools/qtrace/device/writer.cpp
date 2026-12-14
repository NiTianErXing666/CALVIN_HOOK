#include "writer.h"

#include <pthread.h>

#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "config.h"
#include "trace_format.h"

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace qtrace {
namespace {

const char* Safe(const char* s) { return s != nullptr ? s : ""; }

std::string Hex64(uint64_t v) {
    char buf[32];
    snprintf(buf, sizeof(buf), "0x%llx", (unsigned long long)v);
    return std::string(buf);
}

// Appends `s` escaped for a JSON string (quotes, backslashes, control chars).
void EscapeAppend(std::string* out, const char* s) {
    if (s == nullptr) return;
    for (const unsigned char* p = (const unsigned char*)s; *p != 0; ++p) {
        switch (*p) {
            case '"':
                *out += "\\\"";
                break;
            case '\\':
                *out += "\\\\";
                break;
            case '\n':
                *out += "\\n";
                break;
            case '\r':
                *out += "\\r";
                break;
            case '\t':
                *out += "\\t";
                break;
            case '\b':
                *out += "\\b";
                break;
            case '\f':
                *out += "\\f";
                break;
            default:
                if (*p < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", (unsigned int)*p);
                    *out += buf;
                } else {
                    *out += (char)*p;
                }
                break;
        }
    }
}

void AppendStr(std::string* out, const char* key, const char* value) {
    *out += ",\"";
    *out += key;
    *out += "\":\"";
    EscapeAppend(out, value);
    *out += '"';
}

void AppendNum(std::string* out, const char* key, uint64_t value) {
    char buf[48];
    snprintf(buf, sizeof(buf), ",\"%s\":%llu", key,
             (unsigned long long)value);
    *out += buf;
}

std::string TidPrefix(int tid) {
    return "[tid " + std::to_string(tid) + "] ";
}

std::string RegKey(int reg) {
    const char* name = GprName(reg);
    if (name != nullptr) return name;
    return "r" + std::to_string(reg);
}

}  // namespace

const char* GprName(int index) {
    static const char* const kNames[] = {
        "x0",  "x1",  "x2",  "x3",  "x4",  "x5",  "x6",  "x7",  "x8",
        "x9",  "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17",
        "x18", "x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26",
        "x27", "x28", "x29", "lr",  "sp",  "nzcv",
    };
    const int count = (int)(sizeof(kNames) / sizeof(kNames[0]));
    if (index < 0 || index >= count) return nullptr;
    return kNames[index];
}

namespace {

// Two-level output pipeline:
//   L1: a per-thread staging buffer (appended under no lock)
//   L2: a single shared queue drained by a background flush thread
// The traced thread never blocks on disk I/O; each batch is fwrite+fflush'd
// by the flush thread (a checkpoint every L1 batch).
constexpr size_t kL1Bytes = 1u << 20;

struct Batch {
    FILE* fp = nullptr;
    std::vector<uint8_t> data;
    std::atomic<int>* pending = nullptr;
    std::condition_variable* done = nullptr;
    std::mutex* done_mutex = nullptr;  // pairs with `done`: no lost wakeup
};

struct FlushState {
    std::mutex queue_mutex;
    std::condition_variable queue_cv;
    std::deque<Batch> queue;
    std::once_flag once;
    std::atomic<bool> ok{false};
    std::mutex writers_mutex;
    std::vector<Writer*>* writers = nullptr;
    std::once_flag atexit_once;
};

// Intentionally never destroyed: the detached flush thread may still be
// waiting on the queue at process exit, and destroying the condition variable
// under it deadlocks the exit sequence.
FlushState& FS() {
    static FlushState* state = new FlushState;
    return *state;
}

void FlushLoop() {
    for (;;) {
        Batch b;
        {
            std::unique_lock<std::mutex> lock(FS().queue_mutex);
            FS().queue_cv.wait(lock, [] { return !FS().queue.empty(); });
            b = std::move(FS().queue.front());
            FS().queue.pop_front();
        }
        if (b.fp != nullptr && !b.data.empty()) {
            fwrite(b.data.data(), 1, b.data.size(), b.fp);
            fflush(b.fp);  // checkpoint: a crash loses at most the L1 tail
        }
        if (b.pending != nullptr) {
            if (b.pending->fetch_sub(1) == 1 && b.done != nullptr) {
                // Publish the new count under the waiter's mutex, or a notify
                // racing the predicate check is lost and Flush() waits forever.
                if (b.done_mutex != nullptr) {
                    std::lock_guard<std::mutex> lock(*b.done_mutex);
                }
                b.done->notify_all();
            }
        }
    }
}

void StartFlushThread() {
    std::call_once(FS().once, [] {
        pthread_t t;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 256 * 1024);
        if (pthread_create(
                &t, &attr,
                [](void*) -> void* {
                    FlushLoop();
                    return nullptr;
                },
                nullptr) == 0) {
            pthread_setname_np(t, "qtrace-flush");
            pthread_detach(t);
            FS().ok.store(true, std::memory_order_release);
        }
        pthread_attr_destroy(&attr);
    });
}

void FlushAllWriters() {
    std::vector<Writer*> list;
    {
        std::lock_guard<std::mutex> lock(FS().writers_mutex);
        if (FS().writers != nullptr) list = *FS().writers;
    }
    for (Writer* w : list) w->Flush();
}

uint64_t NowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000 + static_cast<uint64_t>(ts.tv_nsec) / 1000000;
}

std::atomic<uint64_t> g_budget_max{UINT64_MAX};
std::atomic<uint64_t> g_budget_used{0};
std::atomic<bool> g_budget_full{false};

void PutU8(std::vector<uint8_t>* v, uint8_t x) { v->push_back(x); }

void PutU16(std::vector<uint8_t>* v, uint16_t x) {
    v->push_back(static_cast<uint8_t>(x));
    v->push_back(static_cast<uint8_t>(x >> 8));
}

void PutU32(std::vector<uint8_t>* v, uint32_t x) {
    for (int i = 0; i < 4; i++) v->push_back(static_cast<uint8_t>(x >> (8 * i)));
}

void PutU64(std::vector<uint8_t>* v, uint64_t x) {
    for (int i = 0; i < 8; i++) v->push_back(static_cast<uint8_t>(x >> (8 * i)));
}

void PutStr(std::vector<uint8_t>* v, const char* s) {
    const size_t len = s != nullptr ? std::strlen(s) : 0;
    const uint16_t n = static_cast<uint16_t>(len > 0xFFFF ? 0xFFFF : len);
    PutU16(v, n);
    if (n != 0) v->insert(v->end(), s, s + n);
}

}  // namespace

void SetTraceBudget(uint64_t bytes) {
    g_budget_max.store(bytes == 0 ? UINT64_MAX : bytes, std::memory_order_relaxed);
    g_budget_used.store(0, std::memory_order_relaxed);
    g_budget_full.store(false, std::memory_order_relaxed);
}

uint64_t TraceBytesUsed() { return g_budget_used.load(std::memory_order_relaxed); }

bool TraceBudgetExhausted() { return g_budget_full.load(std::memory_order_relaxed); }

// One lock acquisition covers kWindowBytes of records. The trace thread is
// the only producer; the lock only excludes an external Flush()/destructor,
// which is rare. FlushBuffer() therefore requires the lock to be held.
constexpr size_t kWindowBytes = 64 * 1024;

bool Writer::Begin(size_t n) {
    if (fp_ == nullptr || failed_ || n == 0) return false;
    if (!in_window_) {
        emit_mutex_.lock();
        in_window_ = true;
        window_end_ = buf_.size() + kWindowBytes;
    }
    if (local_budget_) {
        if (local_max_ != UINT64_MAX && local_used_ + n > local_max_) {
            if (!local_full_) {
                local_full_ = true;
                const size_t at = buf_.size();
                buf_.resize(at + 9);
                uint8_t* q = buf_.data() + at;
                q[0] = trace::kTrunc;
                std::memcpy(q + 1, &local_used_, 8);
            }
            End();
            return false;
        }
        if (local_max_ != UINT64_MAX) local_used_ += n;
        return true;
    }
    const uint64_t max = g_budget_max.load(std::memory_order_relaxed);
    if (max != UINT64_MAX) {
        uint64_t cur = g_budget_used.load(std::memory_order_relaxed);
        for (;;) {
            if (cur + n > max) {
                if (!g_budget_full.exchange(true, std::memory_order_relaxed)) {
                    // Marker for the offline reader, appended in order.
                    const size_t at = buf_.size();
                    buf_.resize(at + 9);
                    uint8_t* q = buf_.data() + at;
                    q[0] = trace::kTrunc;
                    std::memcpy(q + 1, &cur, 8);
                }
                End();
                return false;
            }
            if (g_budget_used.compare_exchange_weak(cur, cur + n,
                                                    std::memory_order_relaxed)) {
                break;
            }
        }
    }
    return true;
}

void Writer::SetLocalBudget(uint64_t max_bytes) {
    local_budget_ = true;
    local_max_ = max_bytes == 0 ? UINT64_MAX : max_bytes;
    local_used_ = 0;
    local_full_ = false;
}

bool Writer::BudgetFull() const {
    return local_budget_ ? local_full_ : TraceBudgetExhausted();
}

uint8_t* Writer::Slot(size_t n) {
    const size_t at = buf_.size();
    buf_.resize(at + n);
    return buf_.data() + at;
}

void Writer::End() {
    if (!in_window_) return;
    const size_t size = buf_.size();
    bool due = size >= kL1Bytes;
    // clock_gettime is far too expensive to call per record; checking it
    // every 256 records still bounds a flush to a few hundred records.
    if (!due && flush_ms_ != 0 && ((++tick_ & 0xFFu) == 0)) {
        const uint64_t now = NowMs();
        if (now - last_flush_ms_ >= flush_ms_) {
            due = true;
            last_flush_ms_ = now;
        }
    }
    if (due) FlushBuffer();  // moves buf_ out from under the window
    if (due || size >= window_end_) {
        emit_mutex_.unlock();
        in_window_ = false;
    }
}

bool Writer::Emit(std::vector<uint8_t>* rec) {
    if (rec == nullptr || rec->empty()) return false;
    const size_t n = rec->size();
    if (!Begin(n)) return false;
    std::memcpy(Slot(n), rec->data(), n);
    End();
    return true;
}

void Writer::FlushBuffer() {
    if (buf_.empty() || fp_ == nullptr) return;
    StartFlushThread();
    if (!FS().ok.load(std::memory_order_acquire)) {
        // No flush thread (pthread_create failed): write synchronously.
        fwrite(buf_.data(), 1, buf_.size(), fp_);
        fflush(fp_);
        buf_.clear();
        return;
    }
    pending_.fetch_add(1, std::memory_order_relaxed);
    Batch b;
    b.fp = fp_;
    b.data = std::move(buf_);
    b.pending = &pending_;
    b.done = &done_cv_;
    b.done_mutex = &done_mutex_;
    {
        std::lock_guard<std::mutex> lock(FS().queue_mutex);
        FS().queue.push_back(std::move(b));
    }
    FS().queue_cv.notify_one();
    buf_.clear();
    buf_.reserve(kL1Bytes);
}

uint32_t Writer::Intern(const char* s) {
    if (s == nullptr || s[0] == 0) return 0;
    const auto it = interned_.find(s);
    if (it != interned_.end()) return it->second;
    const size_t len = std::strlen(s);
    if (len > 0xFFFF) return 0;  // cannot be encoded
    const uint32_t id = next_string_++;
    std::vector<uint8_t> rec;
    rec.reserve(7 + len);
    PutU8(&rec, trace::kStr);
    PutU32(&rec, id);
    PutStr(&rec, s);
    Emit(&rec);
    interned_.emplace(s, id);
    return id;
}

void Writer::BinInsn(uint64_t n, uint64_t pc, uint32_t sym_id, uint32_t asm_id,
                     const RegChange* chg, size_t nchg, uint8_t flags) {
    const size_t count = nchg > 32 ? 32 : nchg;
    const size_t len = 23 + count * 17;
    if (!Begin(len)) return;
    uint8_t* p = Slot(len);
    *p++ = trace::kInsn;
    std::memcpy(p, &n, 4);  // n is a u32 in the record
    p += 4;
    std::memcpy(p, &pc, 8);
    p += 8;
    std::memcpy(p, &sym_id, 4);
    p += 4;
    std::memcpy(p, &asm_id, 4);
    p += 4;
    *p++ = static_cast<uint8_t>(count);
    for (size_t i = 0; i < count; i++) {
        *p++ = static_cast<uint8_t>(chg[i].reg);
        std::memcpy(p, &chg[i].before, 8);
        p += 8;
        std::memcpy(p, &chg[i].after, 8);
        p += 8;
    }
    *p = flags;
    End();
}

void Writer::Block(uint64_t n, uint64_t pc, uint64_t end, const RegChange* chg, size_t nchg) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        BinBlock(n, pc, end, chg, nchg);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(128 + nchg * 48);
        l += "{\"k\":\"block\"";
        AppendNum(&l, "n", n);
        l += ",\"pc\":\"";
        l += Hex64(pc);
        l += "\",\"end\":\"";
        l += Hex64(end);
        l += '"';
        if (nchg > 0 && chg != nullptr) {
            l += ",\"chg\":{";
            for (size_t i = 0; i < nchg; ++i) {
                if (i != 0) l += ',';
                l += '"';
                l += RegKey(chg[i].reg);
                l += "\":[\"";
                l += Hex64(chg[i].before);
                l += "\",\"";
                l += Hex64(chg[i].after);
                l += "\"]";
            }
            l += '}';
        }
        l += "}\n";
        Line("%s", l.c_str());
    }
}

void Writer::BinBlock(uint64_t n, uint64_t pc, uint64_t end, const RegChange* chg, size_t nchg) {
    const size_t count = nchg > 32 ? 32 : nchg;
    const size_t len = 22 + count * 17;
    if (!Begin(len)) return;
    uint8_t* p = Slot(len);
    *p++ = trace::kBlock;
    std::memcpy(p, &n, 4);
    p += 4;
    std::memcpy(p, &pc, 8);
    p += 8;
    std::memcpy(p, &end, 8);
    p += 8;
    *p++ = static_cast<uint8_t>(count);
    for (size_t i = 0; i < count; i++) {
        *p++ = static_cast<uint8_t>(chg[i].reg);
        std::memcpy(p, &chg[i].before, 8);
        p += 8;
        std::memcpy(p, &chg[i].after, 8);
        p += 8;
    }
    End();
}

void Writer::BinMem(uint64_t n, const MemAccRec& m) {
    const size_t text_len = m.has_text ? std::strlen(m.text) : 0;
    const uint16_t tl = static_cast<uint16_t>(text_len > 0xFFFF ? 0xFFFF : text_len);
    const size_t len = 29 + tl;
    if (!Begin(len)) return;
    uint8_t* p = Slot(len);
    *p++ = trace::kMem;
    std::memcpy(p, &n, 4);
    p += 4;
    *p++ = m.write ? 1 : 0;
    std::memcpy(p, &m.addr, 8);
    p += 8;
    std::memcpy(p, &m.size, 4);
    p += 4;
    *p++ = m.has_value ? 1 : 0;
    std::memcpy(p, &m.value, 8);
    p += 8;
    std::memcpy(p, &tl, 2);
    p += 2;
    if (tl != 0) std::memcpy(p, m.text, tl);
    End();
}

void Writer::BinMemPc(uint64_t pc, const MemAccRec& m) {
    const size_t len = 31;
    if (!Begin(len)) return;
    uint8_t* p = Slot(len);
    *p++ = trace::kMemPc;
    std::memcpy(p, &pc, 8);
    p += 8;
    *p++ = m.write ? 1 : 0;
    std::memcpy(p, &m.addr, 8);
    p += 8;
    std::memcpy(p, &m.size, 4);
    p += 4;
    *p++ = m.has_value ? 1 : 0;
    std::memcpy(p, &m.value, 8);
    p += 8;
    End();
}

void Writer::BinCall(uint64_t n, uint64_t pc, uint64_t target, uint32_t sym_id,
                     const CallArg* args, int nargs) {
    if (nargs < 0) nargs = 0;
    if (nargs > 8) nargs = 8;
    std::vector<uint8_t> rec;
    rec.reserve(32 + nargs * 16);
    PutU8(&rec, trace::kCall);
    PutU32(&rec, static_cast<uint32_t>(n));
    PutU64(&rec, pc);
    PutU64(&rec, target);
    PutU32(&rec, sym_id);
    for (int i = 0; i < 8; i++) {
        PutU64(&rec, i < nargs ? args[i].value : 0);
    }
    uint8_t nstr = 0;
    for (int i = 0; i < nargs; i++) {
        if (args[i].has_text) nstr++;
    }
    PutU8(&rec, nstr);
    for (int i = 0; i < nargs; i++) {
        if (!args[i].has_text) continue;
        PutU8(&rec, static_cast<uint8_t>(i));
        PutStr(&rec, args[i].text);
    }
    Emit(&rec);
}

void Writer::BinRet(uint64_t n, uint64_t pc, uint64_t x0, bool has_q0,
                    const uint64_t* q0, const char* text) {
    std::vector<uint8_t> rec;
    rec.reserve(40);
    PutU8(&rec, trace::kRet);
    PutU32(&rec, static_cast<uint32_t>(n));
    PutU64(&rec, pc);
    PutU64(&rec, x0);
    PutU8(&rec, has_q0 ? 1 : 0);
    if (has_q0) {
        PutU64(&rec, q0[0]);
        PutU64(&rec, q0[1]);
    }
    PutStr(&rec, text);
    Emit(&rec);
}

void Writer::BinJni(uint64_t n, const std::vector<JniValue>& args) {
    std::vector<uint8_t> rec;
    rec.reserve(8 + args.size() * 32);
    PutU8(&rec, trace::kJni);
    PutU32(&rec, static_cast<uint32_t>(n));
    PutU16(&rec, static_cast<uint16_t>(args.size() > 0xFFFF ? 0xFFFF : args.size()));
    for (const JniValue& v : args) {
        PutU8(&rec, static_cast<uint8_t>(v.index));
        PutU8(&rec, static_cast<uint8_t>(v.type));
        PutStr(&rec, v.has_text ? v.text : nullptr);
    }
    Emit(&rec);
}

void Writer::BinJniRet(uint64_t n, const char* text) {
    std::vector<uint8_t> rec;
    rec.reserve(16);
    PutU8(&rec, trace::kJniRet);
    PutU32(&rec, static_cast<uint32_t>(n));
    PutStr(&rec, text);
    Emit(&rec);
}

void Writer::BinEnd(uint32_t reason_id, uint64_t insns, uint64_t ret, const char* text) {
    std::vector<uint8_t> rec;
    rec.reserve(32);
    PutU8(&rec, trace::kEnd);
    PutU32(&rec, reason_id);
    PutU64(&rec, insns);
    PutU64(&rec, ret);
    PutStr(&rec, text);
    Emit(&rec);
}

Writer::~Writer() {
    if (fp_ != nullptr) {
        Flush();
        {
            std::lock_guard<std::mutex> lock(FS().writers_mutex);
            if (FS().writers != nullptr) {
                for (size_t i = 0; i < FS().writers->size(); i++) {
                    if ((*FS().writers)[i] == this) {
                        FS().writers->erase(FS().writers->begin() + static_cast<ptrdiff_t>(i));
                        break;
                    }
                }
            }
        }
        fclose(fp_);
        fp_ = nullptr;
    }
}

bool Writer::Open(const Config& cfg, int pid, int tid, std::string* err) {
    if (fp_ != nullptr) {
        if (err != nullptr) *err = "writer already open";
        return false;
    }
    const std::string path = ExpandPath(cfg.out, pid, tid);
    // "e" is close-on-exec; both glibc and bionic accept it.
    fp_ = fopen(path.c_str(), "we");
    if (fp_ == nullptr) {
        if (err != nullptr) {
            *err = "cannot open '" + path + "': " + strerror(errno);
        }
        return false;
    }
    // Let stdio manage the buffer (freed on fclose) so records are batched.
    (void)setvbuf(fp_, nullptr, _IOFBF, 64 * 1024);
    format_ = cfg.format;
    flush_ms_ = cfg.flush_ms;
    last_flush_ms_ = NowMs();
    {
        std::lock_guard<std::mutex> lock(FS().writers_mutex);
        if (FS().writers == nullptr) FS().writers = new std::vector<Writer*>;
        FS().writers->push_back(this);
        std::call_once(FS().atexit_once, [] { atexit(FlushAllWriters); });
    }
    if (format_ == OutFormat::Bin) {
        if (fwrite(trace::kMagic, 1, sizeof(trace::kMagic), fp_) != sizeof(trace::kMagic)) {
            fclose(fp_);
            fp_ = nullptr;
            if (err != nullptr) *err = "cannot write the trace header";
            return false;
        }
        // Counted against the budget like every other byte.
        if (local_budget_) {
            local_used_ = sizeof(trace::kMagic);
        } else {
            uint64_t cur = g_budget_used.load(std::memory_order_relaxed);
            g_budget_used.store(cur + sizeof(trace::kMagic), std::memory_order_relaxed);
        }
    }
    pid_ = pid;
    tid_ = tid;
    bytes_ = 0;
    failed_ = false;
    return true;
}

void Writer::Meta(const char* module, const char* target, const char* signature,
                  const char* modules, uint64_t module_base, uint64_t tramp,
                  uint32_t target_off, uint32_t patch_insns) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        std::vector<uint8_t> rec;
        rec.reserve(72);
        PutU8(&rec, trace::kMeta);
        PutU8(&rec, trace::kVersion);
        PutU16(&rec, 0);
        PutU32(&rec, static_cast<uint32_t>(pid_));
        PutU32(&rec, static_cast<uint32_t>(tid_));
        PutStr(&rec, module);
        PutStr(&rec, target);
        PutStr(&rec, signature);
        PutStr(&rec, modules);
        PutU64(&rec, module_base);
        PutU64(&rec, tramp);
        PutU32(&rec, target_off);
        PutU32(&rec, patch_insns);
        Emit(&rec);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(256);
        l += "{\"k\":\"meta\",\"v\":2";
        AppendNum(&l, "pid", (uint64_t)(uint32_t)pid_);
        AppendNum(&l, "tid", (uint64_t)(uint32_t)tid_);
        AppendStr(&l, "module", module);
        AppendStr(&l, "target", target);
        AppendStr(&l, "sig", signature);
        AppendStr(&l, "modules", modules);
        AppendNum(&l, "base", module_base);
        AppendNum(&l, "tramp", tramp);
        AppendNum(&l, "target_off", target_off);
        AppendNum(&l, "patch", patch_insns);
        l += "}\n";
        Line("%s", l.c_str());
    } else {
        Line("# qtrace pid=%d tid=%d module=%s target=%s base=%llx off=%x patch=%u tramp=%llx sig=%s\n",
             pid_, tid_, Safe(module), Safe(target),
             static_cast<unsigned long long>(module_base), target_off, patch_insns,
             static_cast<unsigned long long>(tramp), Safe(signature));
    }
}

void Writer::Insn(uint64_t n, uint64_t pc, const char* sym,
                  const char* asm_text, const RegChange* chg, size_t nchg,
                  bool is_call, bool is_ret) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        const uint32_t sym_id = Intern(sym);
        const uint32_t asm_id = Intern(asm_text);
        uint8_t flags = 0;
        if (is_call) flags |= trace::kInsnCall;
        if (is_ret) flags |= trace::kInsnRet;
        BinInsn(n, pc, sym_id, asm_id, chg, nchg, flags);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(256 + nchg * 48);
        l += "{\"k\":\"insn\"";
        AppendNum(&l, "n", n);
        l += ",\"pc\":\"";
        l += Hex64(pc);
        l += '"';
        AppendStr(&l, "sym", sym);
        AppendStr(&l, "asm", asm_text);
        if (is_call) l += ",\"call\":true";
        if (is_ret) l += ",\"ret\":true";
        if (nchg > 0 && chg != nullptr) {
            l += ",\"chg\":{";
            for (size_t i = 0; i < nchg; ++i) {
                if (i != 0) l += ',';
                l += '"';
                l += RegKey(chg[i].reg);
                l += "\":[\"";
                l += Hex64(chg[i].before);
                l += "\",\"";
                l += Hex64(chg[i].after);
                l += "\"]";
            }
            l += '}';
        }
        l += "}\n";
        Line("%s", l.c_str());
    } else {
        std::string l = TidPrefix(tid_);
        l += "#" + std::to_string(n) + " " + Hex64(pc) + " " + Safe(sym) + "  " +
             Safe(asm_text);
        if (nchg > 0 && chg != nullptr) {
            for (size_t i = 0; i < nchg; ++i) {
                l += "  " + RegKey(chg[i].reg) + "=" + Hex64(chg[i].before) +
                     "->" + Hex64(chg[i].after);
            }
        }
        l += '\n';
        Line("%s", l.c_str());
    }
}

void Writer::InsnCached(uint64_t n, uint64_t pc, uint32_t sym_id, uint32_t asm_id,
                        const RegChange* chg, size_t nchg, uint8_t flags) {
    if (fp_ == nullptr || format_ != OutFormat::Bin) return;
    BinInsn(n, pc, sym_id, asm_id, chg, nchg, flags);
}

void Writer::Mem(uint64_t n, const MemAccRec& m) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        BinMem(n, m);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(192);
        l += "{\"k\":\"mem\"";
        AppendNum(&l, "n", n);
        AppendStr(&l, "op", m.write ? "w" : "r");
        l += ",\"addr\":\"";
        l += Hex64(m.addr);
        l += '"';
        AppendNum(&l, "sz", m.size);
        if (m.has_value) {
            l += ",\"val\":\"";
            l += Hex64(m.value);
            l += '"';
        }
        if (m.has_text) AppendStr(&l, "str", m.text);
        l += "}\n";
        Line("%s", l.c_str());
    } else {
        std::string l = TidPrefix(tid_);
        l += "#" + std::to_string(n) + " mem " + (m.write ? "w" : "r") + " " +
             Hex64(m.addr) + " sz=" + std::to_string(m.size);
        if (m.has_value) l += " val=" + Hex64(m.value);
        if (m.has_text) {
            l += " \"";
            EscapeAppend(&l, m.text);
            l += '"';
        }
        l += '\n';
        Line("%s", l.c_str());
    }
}

void Writer::MemPc(uint64_t pc, const MemAccRec& m) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        BinMemPc(pc, m);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(160);
        l += "{\"k\":\"mem_pc\",\"pc\":\"";
        l += Hex64(pc);
        l += "\",\"op\":\"";
        l += m.write ? 'w' : 'r';
        l += "\",\"addr\":\"";
        l += Hex64(m.addr);
        l += '"';
        AppendNum(&l, "sz", m.size);
        if (m.has_value) {
            l += ",\"val\":\"";
            l += Hex64(m.value);
            l += '"';
        }
        l += "}\n";
        Line("%s", l.c_str());
    } else {
        std::string l = TidPrefix(tid_);
        l += "mem_pc " + Hex64(pc) + " " + (m.write ? "w" : "r") + " " +
             Hex64(m.addr) + " sz=" + std::to_string(m.size);
        if (m.has_value) l += " val=" + Hex64(m.value);
        l += '\n';
        Line("%s", l.c_str());
    }
}

void Writer::Call(uint64_t n, uint64_t pc, uint64_t target, const char* sym,
                  const CallArg* args, int nargs) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        BinCall(n, pc, target, Intern(sym), args, nargs);
        return;
    }
    if (nargs < 0) nargs = 0;
    if (nargs > 8) nargs = 8;
    if (args == nullptr) nargs = 0;

    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(256 + (size_t)nargs * 32);
        l += "{\"k\":\"call\"";
        AppendNum(&l, "n", n);
        l += ",\"pc\":\"";
        l += Hex64(pc);
        l += "\",\"tgt\":\"";
        l += Hex64(target);
        l += '"';
        AppendStr(&l, "sym", sym);
        l += ",\"args\":{";
        for (int i = 0; i < nargs; ++i) {
            if (i != 0) l += ',';
            l += "\"x" + std::to_string(i) + "\":\"" + Hex64(args[i].value) +
                 '"';
        }
        l += "},\"strs\":{";
        bool first_str = true;
        for (int i = 0; i < nargs; ++i) {
            if (!args[i].has_text) continue;
            if (!first_str) l += ',';
            first_str = false;
            l += "\"x" + std::to_string(i) + "\":\"";
            EscapeAppend(&l, args[i].text);
            l += '"';
        }
        l += "}}\n";
        Line("%s", l.c_str());
    } else {
        std::string l = TidPrefix(tid_);
        l += "#" + std::to_string(n) + " call " + Safe(sym) + "(";
        for (int i = 0; i < nargs; ++i) {
            if (i != 0) l += ", ";
            l += "x" + std::to_string(i) + "=";
            if (args[i].has_text) {
                l += '"';
                EscapeAppend(&l, args[i].text);
                l += '"';
            } else {
                l += Hex64(args[i].value);
            }
        }
        l += ")\n";
        Line("%s", l.c_str());
    }
}

void Writer::Ret(uint64_t n, uint64_t pc, uint64_t x0, bool has_q0,
                 const uint64_t* q0, const char* text) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        BinRet(n, pc, x0, has_q0, q0, text);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(192);
        l += "{\"k\":\"ret\"";
        AppendNum(&l, "n", n);
        l += ",\"pc\":\"";
        l += Hex64(pc);
        l += "\",\"x0\":\"";
        l += Hex64(x0);
        l += '"';
        if (has_q0 && q0 != nullptr) {
            // 128-bit value: high 64 bits first, both padded to 16 digits.
            char buf[40];
            snprintf(buf, sizeof(buf), "0x%016llx%016llx",
                     (unsigned long long)q0[1], (unsigned long long)q0[0]);
            l += ",\"q0\":\"";
            l += buf;
            l += '"';
        }
        if (text != nullptr && text[0] != 0) AppendStr(&l, "str", text);
        l += "}\n";
        Line("%s", l.c_str());
    } else {
        std::string l = TidPrefix(tid_);
        l += "#" + std::to_string(n) + " ret x0=" + Hex64(x0);
        if (text != nullptr && text[0] != 0) {
            l += " \"";
            EscapeAppend(&l, text);
            l += '"';
        }
        l += '\n';
        Line("%s", l.c_str());
    }
}

void Writer::JniArgs(uint64_t n, const std::vector<JniValue>& args) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        BinJni(n, args);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(256 + args.size() * 48);
        l += "{\"k\":\"jni\"";
        AppendNum(&l, "n", n);
        l += ",\"args\":[";
        for (size_t i = 0; i < args.size(); ++i) {
            if (i != 0) l += ',';
            l += "{\"i\":";
            l += std::to_string(args[i].index);
            l += ",\"t\":\"";
            l += args[i].type != 0 ? args[i].type : '?';
            l += '"';
            if (args[i].has_text) AppendStr(&l, "v", args[i].text);
            l += '}';
        }
        l += "]}\n";
        Line("%s", l.c_str());
    } else {
        std::string l = TidPrefix(tid_);
        l += "#" + std::to_string(n) + " jni";
        for (const JniValue& v : args) {
            l += " ";
            l += std::to_string(v.index);
            l += ":";
            l += v.type != 0 ? v.type : '?';
            l += "=";
            if (v.has_text) {
                l += '"';
                EscapeAppend(&l, v.text);
                l += '"';
            } else {
                l += "?";
            }
        }
        l += '\n';
        Line("%s", l.c_str());
    }
}

void Writer::JniReturn(uint64_t n, const char* text) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        BinJniRet(n, text);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l += "{\"k\":\"jniret\"";
        AppendNum(&l, "n", n);
        if (text != nullptr) AppendStr(&l, "v", text);
        l += "}\n";
        Line("%s", l.c_str());
    } else {
        std::string l = TidPrefix(tid_);
        l += "#" + std::to_string(n) + " jniret";
        if (text != nullptr) {
            l += " \"";
            EscapeAppend(&l, text);
            l += '"';
        }
        l += '\n';
        Line("%s", l.c_str());
    }
}

void Writer::End(const char* reason, uint64_t insns, uint64_t ret,
                 const char* text) {
    if (fp_ == nullptr) return;
    if (format_ == OutFormat::Bin) {
        BinEnd(Intern(reason), insns, ret, text);
        return;
    }
    if (format_ == OutFormat::Jsonl) {
        std::string l;
        l.reserve(192);
        l += "{\"k\":\"end\"";
        AppendStr(&l, "reason", reason);
        AppendNum(&l, "insns", insns);
        l += ",\"ret\":\"";
        l += Hex64(ret);
        l += '"';
        if (text != nullptr && text[0] != 0) AppendStr(&l, "str", text);
        l += "}\n";
        Line("%s", l.c_str());
    } else {
        Line("# end reason=%s insns=%llu ret=0x%llx\n", Safe(reason),
             (unsigned long long)insns, (unsigned long long)ret);
    }
}

void Writer::Flush() {
    if (fp_ == nullptr) return;
    std::lock_guard<std::recursive_mutex> lock(emit_mutex_);
    FlushBuffer();
    if (pending_.load(std::memory_order_relaxed) != 0) {
        std::unique_lock<std::mutex> lock(done_mutex_);
        done_cv_.wait(lock, [this] { return pending_.load(std::memory_order_relaxed) == 0; });
    }
    fflush(fp_);
}

void Writer::Line(const char* fmt, ...) {
    if (fp_ == nullptr || failed_) return;
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    const int n = vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (n <= 0) {
        va_end(ap2);
        return;
    }
    std::vector<uint8_t> rec(static_cast<size_t>(n) + 1);
    vsnprintf(reinterpret_cast<char*>(rec.data()), rec.size(), fmt, ap2);
    va_end(ap2);
    rec.resize(static_cast<size_t>(n));
    if (!Emit(&rec)) {
        // A full disk or an exhausted budget must not cost full tracing
        // overhead for nothing: disable this writer for the rest of the
        // thread's life.
        if (!BudgetFull()) {
            failed_ = true;
#if defined(__ANDROID__)
            __android_log_print(ANDROID_LOG_WARN, "qtrace", "trace write failed; writer disabled");
#else
            fprintf(stderr, "qtrace: trace write failed; writer disabled\n");
#endif
        }
    }
}

void Writer::JsonEscape(const char* s, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    std::string tmp;
    EscapeAppend(&tmp, s);
    size_t n = tmp.size();
    if (n > cap - 1) n = cap - 1;
    if (n > 0) memcpy(out, tmp.data(), n);
    out[n] = '\0';
}

}  // namespace qtrace
