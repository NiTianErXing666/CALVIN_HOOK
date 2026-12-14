// Host unit test for the binary trace format and the global byte budget.
//
// Build: g++ -std=c++17 -O2 -Wall -Wextra -I device device/config.cpp
//        device/writer.cpp unit/test_bin_format.cpp -o /tmp/test_bin_format
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "trace_format.h"
#include "writer.h"

namespace {

int g_fail = 0;

void Check(bool cond, const char* what) {
    std::printf("%s %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) g_fail++;
}

struct Reader {
    FILE* f = nullptr;
    std::vector<std::string> strings{1};
    bool ok = true;

    bool Read(void* p, size_t n) {
        if (!ok || std::fread(p, 1, n, f) != n) {
            ok = false;
            return false;
        }
        return true;
    }
    bool U8(uint8_t* v) { return Read(v, 1); }
    bool U16(uint16_t* v) {
        uint8_t b[2];
        if (!Read(b, 2)) return false;
        *v = static_cast<uint16_t>(b[0] | (b[1] << 8));
        return true;
    }
    bool U32(uint32_t* v) {
        uint8_t b[4];
        if (!Read(b, 4)) return false;
        *v = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
             (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
        return true;
    }
    bool U64(uint64_t* v) {
        uint8_t b[8];
        if (!Read(b, 8)) return false;
        uint64_t x = 0;
        for (int i = 0; i < 8; i++) x |= static_cast<uint64_t>(b[i]) << (8 * i);
        *v = x;
        return true;
    }
    bool Str(std::string* s) {
        uint16_t n = 0;
        if (!U16(&n)) return false;
        s->resize(n);
        return n == 0 || Read(&(*s)[0], n);
    }
    const std::string& S(uint32_t id) const {
        static const std::string kEmpty;
        return id < strings.size() ? strings[id] : kEmpty;
    }
};

struct Counts {
    int meta = 0, str = 0, insn = 0, mem = 0, call = 0, ret = 0, jni = 0, jniret = 0,
        end = 0, trunc = 0;
};

// Parses the file, checking the magic and counting records. Returns the size.
Counts ParseFile(const char* path, uint64_t* size) {
    Counts c;
    FILE* f = std::fopen(path, "rb");
    if (f == nullptr) return c;
    std::fseek(f, 0, SEEK_END);
    *size = static_cast<uint64_t>(std::ftell(f));
    std::fseek(f, 0, SEEK_SET);
    char magic[4] = {0};
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "QTRB", 4) != 0) {
        std::fclose(f);
        return c;
    }
    Reader r;
    r.f = f;
    uint8_t kind = 0;
    while (r.U8(&kind)) {
        switch (kind) {
            case 0: {
                uint8_t ver = 0;
                uint16_t res = 0;
                uint32_t pid = 0, tid = 0;
                std::string a, b, d, e;
                if (!r.U8(&ver) || !r.U16(&res) || !r.U32(&pid) || !r.U32(&tid) ||
                    !r.Str(&a) || !r.Str(&b) || !r.Str(&d) || !r.Str(&e)) {
                    goto done;
                }
                if (ver >= 2) {
                    uint64_t base = 0, tramp = 0;
                    uint32_t off = 0, patch = 0;
                    if (!r.U64(&base) || !r.U64(&tramp) || !r.U32(&off) || !r.U32(&patch)) {
                        goto done;
                    }
                }
                c.meta++;
                break;
            }
            case 1: {
                uint32_t id = 0;
                std::string s;
                if (!r.U32(&id) || !r.Str(&s)) goto done;
                if (r.strings.size() <= id) r.strings.resize(id + 1);
                r.strings[id] = s;
                c.str++;
                break;
            }
            case 2: {
                uint32_t n = 0, sym = 0, asm_id = 0;
                uint64_t pc = 0;
                uint8_t nchg = 0, flags = 0;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U32(&sym) || !r.U32(&asm_id) ||
                    !r.U8(&nchg)) {
                    goto done;
                }
                for (uint8_t i = 0; i < nchg; i++) {
                    uint8_t reg = 0;
                    uint64_t before = 0, after = 0;
                    if (!r.U8(&reg) || !r.U64(&before) || !r.U64(&after)) goto done;
                }
                if (!r.U8(&flags)) goto done;
                c.insn++;
                break;
            }
            case 3: {
                uint32_t n = 0, size = 0;
                uint8_t op = 0, has_value = 0;
                uint64_t addr = 0, value = 0;
                std::string text;
                if (!r.U32(&n) || !r.U8(&op) || !r.U64(&addr) || !r.U32(&size) ||
                    !r.U8(&has_value) || !r.U64(&value) || !r.Str(&text)) {
                    goto done;
                }
                c.mem++;
                break;
            }
            case 4: {
                uint32_t n = 0, sym = 0;
                uint64_t pc = 0, target = 0, args[8] = {0};
                uint8_t nstr = 0;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U64(&target) || !r.U32(&sym)) goto done;
                for (int i = 0; i < 8; i++) {
                    if (!r.U64(&args[i])) goto done;
                }
                if (!r.U8(&nstr)) goto done;
                for (uint8_t i = 0; i < nstr; i++) {
                    uint8_t idx = 0;
                    std::string text;
                    if (!r.U8(&idx) || !r.Str(&text)) goto done;
                }
                c.call++;
                break;
            }
            case 5: {
                uint32_t n = 0;
                uint64_t pc = 0, x0 = 0;
                uint8_t has_q0 = 0;
                std::string text;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U64(&x0) || !r.U8(&has_q0)) goto done;
                if (has_q0) {
                    uint64_t q[2];
                    if (!r.U64(&q[0]) || !r.U64(&q[1])) goto done;
                }
                if (!r.Str(&text)) goto done;
                c.ret++;
                break;
            }
            case 6: {
                uint32_t n = 0;
                uint16_t count = 0;
                if (!r.U32(&n) || !r.U16(&count)) goto done;
                for (uint16_t i = 0; i < count; i++) {
                    uint8_t idx = 0, type = 0;
                    std::string text;
                    if (!r.U8(&idx) || !r.U8(&type) || !r.Str(&text)) goto done;
                }
                c.jni++;
                break;
            }
            case 7: {
                uint32_t n = 0;
                std::string text;
                if (!r.U32(&n) || !r.Str(&text)) goto done;
                c.jniret++;
                break;
            }
            case 8: {
                uint32_t reason = 0;
                uint64_t insns = 0, ret = 0;
                std::string text;
                if (!r.U32(&reason) || !r.U64(&insns) || !r.U64(&ret) || !r.Str(&text)) {
                    goto done;
                }
                c.end++;
                break;
            }
            case 9: {
                uint64_t total = 0;
                if (!r.U64(&total)) goto done;
                c.trunc++;
                break;
            }
            default:
                goto done;
        }
    }
done:
    std::fclose(f);
    return c;
}

void TestRoundTrip() {
    const char* path = "/tmp/qtrace-bin-unit.bin";
    std::remove(path);
    qtrace::SetTraceBudget(8ull << 20);

    qtrace::Config cfg;
    cfg.format = qtrace::OutFormat::Bin;
    cfg.out = path;
    qtrace::Writer w;
    std::string err;
    Check(w.Open(cfg, 111, 222, &err), "open binary writer");
    w.Meta("libfoo.so", "target_fn", "(II)I", "");
    qtrace::RegChange chg[2] = {{0, 1, 2}, {31, 0x1000, 0xff0}};
    w.Insn(1, 0x1000, "sym+0x0", "mov x0, x1", chg, 2, false, false);
    w.Insn(2, 0x1004, "sym+0x0", "ret", nullptr, 0, false, true);
    qtrace::MemAccRec m;
    m.write = true;
    m.addr = 0x2000;
    m.size = 8;
    m.value = 0xdead;
    m.has_text = true;
    std::snprintf(m.text, sizeof(m.text), "\"hi\"");
    w.Mem(2, m);
    qtrace::CallArg args[8] = {};
    args[0].value = 7;
    args[1].value = 0x3000;
    args[1].has_text = true;
    std::snprintf(args[1].text, sizeof(args[1].text), "\"str\"");
    w.Call(3, 0x1008, 0x9000, "memcpy", args, 8);
    uint64_t q0[2] = {0x4008000000000000ull, 0};
    w.Ret(4, 0x100c, 0x2a, true, q0, "\"ok\"");
    std::vector<qtrace::JniValue> jni(2);
    jni[0].index = 0;
    jni[0].type = 'L';
    std::snprintf(jni[0].text, sizeof(jni[0].text), "0xb400");
    jni[0].has_text = true;
    jni[1].index = 2;
    jni[1].type = 'I';
    std::snprintf(jni[1].text, sizeof(jni[1].text), "41");
    jni[1].has_text = true;
    w.JniArgs(5, jni);
    w.JniReturn(5, "51");
    w.End("return", 5, 0x2a, "\"ok\"");
    w.Flush();  // records sit in the L1 buffer until Flush()/flush_ms/1 MiB

    uint64_t size = 0;
    const Counts c = ParseFile(path, &size);
    Check(c.meta == 1, "meta record");
    Check(c.insn == 2, "insn records");
    Check(c.mem == 1, "mem record");
    Check(c.call == 1, "call record");
    Check(c.ret == 1, "ret record");
    Check(c.jni == 1, "jni record");
    Check(c.jniret == 1, "jniret record");
    Check(c.end == 1, "end record");
    Check(c.str == 5, "interned strings (sym, mov, ret, memcpy, reason)");
}

void TestBudget() {
    const char* path = "/tmp/qtrace-bin-budget.bin";
    std::remove(path);
    const uint64_t kBudget = 1ull << 20;  // 1 MiB
    qtrace::SetTraceBudget(kBudget);

    qtrace::Config cfg;
    cfg.format = qtrace::OutFormat::Bin;
    cfg.out = path;
    qtrace::Writer w;
    std::string err;
    Check(w.Open(cfg, 1, 2, &err), "open budget writer");
    w.Meta("libfoo.so", "t", "", "");
    for (int i = 0; i < 200000; i++) {
        char sym[32];
        std::snprintf(sym, sizeof(sym), "sym%d", i % 64);
        w.Insn(static_cast<uint64_t>(i), 0x1000 + i * 4, sym, "mov x0, x1", nullptr, 0,
               false, false);
    }
    w.Flush();
    uint64_t size = 0;
    const Counts c = ParseFile(path, &size);
    Check(size <= kBudget + 64, "file stays within the budget (+1 marker)");
    Check(c.trunc == 1, "truncation marker present");
    Check(qtrace::TraceBudgetExhausted(), "budget marked exhausted");
    Check(c.insn > 0 && c.insn < 200000, "records stop at the budget");
}

void TestLocalBudget() {
    // A direct-call writer (dgtrace) needs a budget of its own: concurrent
    // writers must not consume each other's cap or the process-wide counter.
    qtrace::SetTraceBudget(8ull << 20);
    const uint64_t kBudget = 64 * 1024;
    const char* path = "/tmp/qtrace-bin-local-budget.bin";
    std::remove(path);

    qtrace::Config cfg;
    cfg.format = qtrace::OutFormat::Bin;
    cfg.out = path;
    qtrace::Writer w;
    w.SetLocalBudget(kBudget);
    std::string err;
    Check(w.Open(cfg, 1, 2, &err), "open local-budget writer");
    w.Meta("libfoo.so", "t", "", "");
    for (int i = 0; i < 20000; i++) {
        w.Insn(static_cast<uint64_t>(i), 0x1000 + i * 4, "libfoo.so+0x1000", "mov x0, x1",
               nullptr, 0, false, false);
    }
    w.Flush();
    uint64_t size = 0;
    const Counts c = ParseFile(path, &size);
    Check(size <= kBudget + 64, "local budget caps its own file");
    Check(c.trunc == 1, "local truncation marker present");
    Check(w.BudgetFull(), "local writer reports budget full");
    Check(qtrace::TraceBytesUsed() == 0 && !qtrace::TraceBudgetExhausted(),
          "local budget leaves the process-wide budget untouched");
}

}  // namespace

int main() {
    TestRoundTrip();
    TestBudget();
    TestLocalBudget();
    if (g_fail != 0) {
        std::printf("%d FAILURES\n", g_fail);
        return 1;
    }
    std::printf("ALL TESTS PASSED\n");
    return 0;
}
