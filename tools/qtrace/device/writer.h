#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "config.h"
#include "jni_decode.h"

namespace qtrace {

// GPR index names: 0..28 -> x0..x28, 29 -> x29, 30 -> lr, 31 -> sp, 32 -> nzcv.
const char* GprName(int index);

// Global byte budget for every trace file of this process. Set once at
// StartTracer; when exhausted all writers stop and the VM stops tracing.
void SetTraceBudget(uint64_t bytes);
uint64_t TraceBytesUsed();
bool TraceBudgetExhausted();

struct RegChange {
    int reg = -1;
    uint64_t before = 0;
    uint64_t after = 0;
};

struct MemAccRec {
    bool write = false;
    uint64_t addr = 0;
    uint32_t size = 0;
    uint64_t value = 0;
    bool has_value = true;  // false for accesses wider than a word
    char text[80] = {0};  // DescribeValue() output
    bool has_text = false;
};

struct CallArg {
    uint64_t value = 0;
    char text[80] = {0};
    bool has_text = false;
};

// Per-thread trace sink. Each instance owns one file (out path expanded with
// %p/%t), so records need no locking.
class Writer {
public:
    ~Writer();

    bool Open(const Config& cfg, int pid, int tid, std::string* err);
    // Use a budget private to this writer instead of the process-wide one.
    // direct.cpp calls this before Open(): concurrent direct calls (e.g. an
    // async init replay next to a synchronous ss trace) must not share one
    // counter, or one run truncates the other.
    void SetLocalBudget(uint64_t max_bytes);
    // True when this writer's budget (local or process-wide) is exhausted.
    bool BudgetFull() const;
    // module_base/tramp/target_off identify the hooked function for trace
    // consumers (tracedb export); 0 means unknown.
    void Meta(const char* module, const char* target, const char* signature,
              const char* modules, uint64_t module_base = 0, uint64_t tramp = 0,
              uint32_t target_off = 0, uint32_t patch_insns = 0);
    void Insn(uint64_t n, uint64_t pc, const char* sym, const char* asm_text,
              const RegChange* chg, size_t nchg, bool is_call, bool is_ret);
    // Hot path: same record, but the caller already interned `sym`/`asm`
    // (0 = none) and decoded the flags. No string work at all.
    void InsnCached(uint64_t n, uint64_t pc, uint32_t sym_id, uint32_t asm_id,
                    const RegChange* chg, size_t nchg, uint8_t flags);
    // Interns text for a caller that caches the id itself.
    uint32_t InternText(const char* s) { return Intern(s); }
    // One basic block entered: [pc, end) and the registers that differ from
    // the previous block entry.
    void Block(uint64_t n, uint64_t pc, uint64_t end, const RegChange* chg, size_t nchg);
    void Mem(uint64_t n, const MemAccRec& m);
    // Block granularity: one memory access, tagged with the instruction that
    // made it (the preceding BLOCK record names the block it belongs to).
    void MemPc(uint64_t pc, const MemAccRec& m);
    void Call(uint64_t n, uint64_t pc, uint64_t target, const char* sym,
              const CallArg* args, int nargs);
    void Ret(uint64_t n, uint64_t pc, uint64_t x0, bool has_q0, const uint64_t* q0,
             const char* text);
    void JniArgs(uint64_t n, const std::vector<JniValue>& args);
    void JniReturn(uint64_t n, const char* text);
    void End(const char* reason, uint64_t insns, uint64_t ret, const char* text);
    void Flush();

private:
    void Line(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    void JsonEscape(const char* s, char* out, size_t cap);

    // Binary records.
    void BinStr(uint32_t id, const char* s);
    uint32_t Intern(const char* s);
    void BinInsn(uint64_t n, uint64_t pc, uint32_t sym_id, uint32_t asm_id,
                 const RegChange* chg, size_t nchg, uint8_t flags);
    void BinBlock(uint64_t n, uint64_t pc, uint64_t end, const RegChange* chg, size_t nchg);
    void BinMem(uint64_t n, const MemAccRec& m);
    void BinMemPc(uint64_t pc, const MemAccRec& m);
    void BinCall(uint64_t n, uint64_t pc, uint64_t target, uint32_t sym_id,
                 const CallArg* args, int nargs);
    void BinRet(uint64_t n, uint64_t pc, uint64_t x0, bool has_q0, const uint64_t* q0,
                const char* text);
    void BinJni(uint64_t n, const std::vector<JniValue>& args);
    void BinJniRet(uint64_t n, const char* text);
    void BinEnd(uint32_t reason_id, uint64_t insns, uint64_t ret, const char* text);
    // Charges the byte budget and appends one record to the L1 buffer.
    // Returns false when the global budget is exhausted or the file failed.
    bool Emit(std::vector<uint8_t>* rec);
    // Record-at-a-time append without a temporary vector. Begin() takes the
    // emit lock once per ~64 KiB window instead of once per record; the
    // returned Slot() pointer stays valid until End() (which may flush).
    bool Begin(size_t n);
    uint8_t* Slot(size_t n);
    void End();
    // Moves the L1 buffer to the shared L2 queue (never blocks on disk).
    // Callers hold emit_mutex_.
    void FlushBuffer();

    std::recursive_mutex emit_mutex_;    // serialises Emit/Flush windows
    bool in_window_ = false;
    size_t window_end_ = 0;
    uint32_t tick_ = 0;                  // records since the last clock check
    bool local_budget_ = false;
    uint64_t local_max_ = UINT64_MAX;
    uint64_t local_used_ = 0;
    bool local_full_ = false;
    std::vector<uint8_t> buf_;           // L1: per-thread staging buffer
    std::atomic<int> pending_{0};        // L2 batches not yet written
    std::mutex done_mutex_;
    std::condition_variable done_cv_;
    bool closed_ = false;
    std::unordered_map<std::string, uint32_t> interned_;
    uint32_t next_string_ = 1;

    FILE* fp_ = nullptr;
    OutFormat format_ = OutFormat::Jsonl;
    int pid_ = 0;
    int tid_ = 0;
    uint64_t bytes_ = 0;
    uint32_t flush_ms_ = 0;
    uint64_t last_flush_ms_ = 0;
    bool failed_ = false;
};

}  // namespace qtrace
