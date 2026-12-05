// Host unit test for `qtrace export`: QTRB -> xdec tracedb engines.
//
// Build: g++ -std=c++17 -O2 -Wall -Wextra -I device -I host device/config.cpp
//            device/writer.cpp host/tracedb_export.cpp unit/test_export.cpp

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "config.h"
#include "trace_format.h"
#include "writer.h"

// host/tracedb_export.cpp
int CommandExportDb(int argc, char** argv);

namespace {

namespace fs = std::filesystem;

int g_fail = 0;

void Check(bool cond, const std::string& what) {
    std::printf("%s %s\n", cond ? "PASS" : "FAIL", what.c_str());
    if (!cond) g_fail++;
}

const uint64_t kBase = 0x10000000ull;
const uint64_t kTramp = 0x20000000ull;
const uint32_t kTarget = 0x1000;
const uint64_t kOther = 0x900000ull;  // an address in another module
// Nested frames are numbered above this base (host/tracedb_export.cpp).
const uint64_t kNested = 1ull << 32;

//   f@0x1000: prologue; bl g@0x1100; ret
//   g@0x1100: mov; blr h@0x1200; ret
//   h@0x1200: add; ret
// Two invocations of f. The first also executes one row outside the module.
void WriteTrace(const std::string& path) {
    qtrace::Config cfg;
    cfg.out = path;
    cfg.format = qtrace::OutFormat::Bin;
    qtrace::Writer w;
    std::string err;
    if (!w.Open(cfg, 100, 200, &err)) {
        std::fprintf(stderr, "open: %s\n", err.c_str());
        std::exit(1);
    }
    w.Meta("libt.so", "f", "", "", kBase, kTramp, kTarget, 1);
    uint64_t n = 0;
    auto insn = [&](uint64_t pc, const char* asm_text, bool call, bool ret) {
        w.Insn(++n, pc, "f", asm_text, nullptr, 0, call, ret);
    };
    auto call = [&](uint64_t pc, uint64_t target) {
        qtrace::CallArg args[8] = {};
        w.Call(n, pc, target, "g", args, 8);
    };
    auto ret = [&](uint64_t pc) { w.Ret(n, pc, 2, false, nullptr, nullptr); };
    for (int inv = 0; inv < 2; inv++) {
        insn(kTramp, "stp x29, x30, [sp, #-0x10]!", false, false);
        insn(kTramp + 4, "b #0x3fffeffc", false, false);  // trampoline branch back
        insn(kBase + 0x1004, "bl #0x1100", true, false);
        call(kBase + 0x1004, kBase + 0x1100);
        insn(kBase + 0x1100, "mov x0, #0x1", false, false);
        insn(kBase + 0x1104, "blr x8", true, false);
        call(kBase + 0x1104, kBase + 0x1200);
        insn(kBase + 0x1200, "add x0, x0, #0x1", false, false);
        insn(kBase + 0x1204, "ret", false, true);
        ret(kBase + 0x1204);
        insn(kBase + 0x1108, "ret", false, true);
        ret(kBase + 0x1108);
        if (inv == 0) insn(kBase + kOther, "nop", false, false);
        insn(kBase + 0x1008, "ret", false, true);
        ret(kBase + 0x1008);
        w.End("return", n, 2, nullptr);
    }
}

// An ELF64 with a single PT_LOAD of 0x2000 bytes at vaddr 0.
void WriteFakeElf(const std::string& path, uint64_t memsz) {
    std::vector<uint8_t> e(64 + 56, 0);
    const uint8_t ident[7] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    std::memcpy(e.data(), ident, sizeof(ident));
    auto put64 = [&](size_t at, uint64_t x) {
        for (int i = 0; i < 8; i++) e[at + i] = static_cast<uint8_t>(x >> (8 * i));
    };
    put64(32, 64);  // e_phoff
    e[54] = 56;     // e_phentsize
    e[56] = 1;      // e_phnum
    e[64] = 1;      // p_type = PT_LOAD
    put64(64 + 40, memsz);
    FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr || std::fwrite(e.data(), 1, e.size(), f) != e.size()) std::exit(1);
    std::fclose(f);
}

std::vector<uint8_t> ReadBytes(const fs::path& path) {
    std::vector<uint8_t> out;
    FILE* f = std::fopen(path.string().c_str(), "rb");
    if (f == nullptr) return out;
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.insert(out.end(), buf, buf + n);
    std::fclose(f);
    return out;
}

std::string ReadText(const fs::path& path) {
    const std::vector<uint8_t> b = ReadBytes(path);
    return std::string(b.begin(), b.end());
}

uint64_t R64(const std::vector<uint8_t>& b, size_t at) {
    uint64_t x = 0;
    for (int i = 0; i < 8; i++) x |= static_cast<uint64_t>(b[at + i]) << (8 * i);
    return x;
}

int Export(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    return CommandExportDb(static_cast<int>(argv.size() - 1), argv.data());
}

fs::path Segment(const std::string& engine) {
    // tid 200, in xdec's decimal thr_%08d form
    return fs::path(engine) / "threads/thr_00000200/segments/seg_00000000";
}

// (callId, parent, callerEntry, callee, callsite, enter, exit, flags) of a callgraph row.
struct Row {
    uint64_t id, parent, caller, callee, callsite, enter, exit;
    uint8_t flags;
};

Row GetRow(const std::vector<uint8_t>& b, size_t index) {
    const size_t at = index * 64;
    return {R64(b, at + 0), R64(b, at + 8), R64(b, at + 16), R64(b, at + 24),
            R64(b, at + 32), R64(b, at + 40), R64(b, at + 48), b[at + 60]};
}

bool Same(const Row& a, const Row& b) {
    return a.id == b.id && a.parent == b.parent && a.caller == b.caller &&
           a.callee == b.callee && a.callsite == b.callsite && a.enter == b.enter &&
           a.exit == b.exit && a.flags == b.flags;
}

std::string Show(const Row& r) {
    char b[256];
    std::snprintf(b, sizeof(b),
                  "{id %llu parent %llu caller %#llx callee %#llx site %#llx "
                  "enter %llu exit %llu flags %u}",
                  static_cast<unsigned long long>(r.id),
                  static_cast<unsigned long long>(r.parent),
                  static_cast<unsigned long long>(r.caller),
                  static_cast<unsigned long long>(r.callee),
                  static_cast<unsigned long long>(r.callsite),
                  static_cast<unsigned long long>(r.enter),
                  static_cast<unsigned long long>(r.exit), r.flags);
    return b;
}

void TestEngines() {
    const fs::path root = "/tmp/qtrace-tests/export";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const std::string trace = (root / "t.bin").string();
    const std::string engine = (root / "engine").string();
    WriteTrace(trace);

    std::printf("== nested callgraph (--calls), no image bound ==\n");
    Check(Export({"qtrace", "export", trace, "-o", engine, "--calls"}) == 0,
          "export --calls returns 0");

    const std::vector<uint8_t> trace_rows = ReadBytes(Segment(engine) / "trace.row");
    // 8 rows per invocation (7 in the body + the trampoline prologue) + 1 foreign row
    Check(trace_rows.size() == 17 * 64, "17 trace rows: the branch back is skipped");
    Check(R64(trace_rows, 8) == kTarget, "trampoline prologue row maps to the entry");
    Check(R64(trace_rows, 7 * 64 + 8) == kOther,
          "without --image a foreign row is kept (offset beyond the image)");

    const std::vector<uint8_t> flat = ReadBytes(Segment(engine) / "callgraph.row");
    Check(flat.size() == 2 * 64, "flat callgraph: one row per invocation");
    Check(Same(GetRow(flat, 0), {1, 0, 0, kTarget, 0, 1, 10, 1}),
          "flat row 1: anchor 0x1000, body [1,10), returned  " + Show(GetRow(flat, 0)));
    Check(Same(GetRow(flat, 1), {2, 0, 0, kTarget, 0, 10, 18, 1}),
          "flat row 2: body [10,18); --calls leaves the flat engine unchanged  " +
              Show(GetRow(flat, 1)));

    const std::string calls = engine + ".calls";
    const std::vector<uint8_t> nested = ReadBytes(Segment(calls) / "callgraph.row");
    Check(nested.size() == 6 * 64, "nested callgraph: 2 top-level + 4 nested frames");
    // Trace ids, invocation 1: 1 prologue, 2 bl, 3 mov, 4 blr, 5 add, 6 h.ret,
    // 7 g.ret, 8 foreign, 9 f.ret. Invocation 2 holds ids 10..17.
    // The flat rows come first in the file; nested frames follow ordered by
    // entry and carry ids above kNested.
    Check(Same(GetRow(nested, 1), {2, 0, 0, kTarget, 0, 10, 18, 1}),
          "nested engine keeps both top-level rows  " + Show(GetRow(nested, 1)));
    Check(Same(GetRow(nested, 2), {kNested, 1, kTarget, 0x1100, 0x1004, 2, 8, 0}),
          "bl frame g: direct, enter at the callsite row, exit past g's ret  " +
              Show(GetRow(nested, 2)));
    Check(Same(GetRow(nested, 3), {kNested + 1, kNested, 0x1100, 0x1200, 0x1104, 5, 7, 1}),
          "blr frame h: indirect, parent g, enter at h's first row  " +
              Show(GetRow(nested, 3)));
    Check(Same(GetRow(nested, 4), {kNested + 2, 2, kTarget, 0x1100, 0x1004, 11, 17, 0}),
          "second invocation: g again, under the second top-level frame  " +
              Show(GetRow(nested, 4)));
    Check(Same(GetRow(nested, 5), {kNested + 3, kNested + 2, 0x1100, 0x1200, 0x1104, 14, 16, 1}),
          "second invocation: h again  " + Show(GetRow(nested, 5)));

    const std::string callees = ReadText(fs::path(calls) / "callees.json");
    Check(callees.find("\"offset\":4352,\"calls\":2,\"insns\":10,\"depth\":1,\"callers\":[4096]") !=
              std::string::npos,
          "callees.json: g called 2x at depth 1 from f  " + callees);
    Check(callees.find("\"offset\":4608,\"calls\":2,\"insns\":4,\"depth\":2,\"callers\":[4352]") !=
              std::string::npos,
          "callees.json: h called 2x at depth 2 from g");
    const std::string manifest = ReadText(fs::path(calls) / "manifest.json");
    Check(manifest.find("\"n_trace\":17,\"n_callgraph\":6,\"n_flow\":") != std::string::npos,
          "nested manifest declares 6 callgraph rows over the same 17 trace rows");
    Check(ReadBytes(Segment(calls) / "trace.row") == trace_rows,
          "nested engine links the flat engine's trace rows");
    Check(ReadBytes(fs::path(calls) / "dicts/mnemonic.dict") ==
              ReadBytes(fs::path(engine) / "dicts/mnemonic.dict"),
          "nested engine shares the mnemonic dictionary");
    Check(Export({"qtrace", "export", trace, "-o", engine, "--calls"}) == 0,
          "re-export replaces both of its own engine directories");

    std::printf("== --image: rows of other modules are left out ==\n");
    const std::string bounded = (root / "bounded").string();
    const std::string elf = (root / "lib.so").string();
    WriteFakeElf(elf, 0x2000);
    Check(Export({"qtrace", "export", trace, "-o", bounded, "--calls", "--image", elf}) == 0,
          "export --image returns 0");
    const std::vector<uint8_t> bounded_rows = ReadBytes(Segment(bounded) / "trace.row");
    Check(bounded_rows.size() == 16 * 64, "the row past the image's PT_LOAD end is dropped");
    const std::vector<uint8_t> bounded_flat =
        ReadBytes(Segment(bounded) / "callgraph.row");
    Check(Same(GetRow(bounded_flat, 0), {1, 0, 0, kTarget, 0, 1, 9, 1}),
          "top-level body ends one row earlier  " + Show(GetRow(bounded_flat, 0)));
    Check(ReadText(fs::path(bounded + ".calls") / "callees.json").find(
              "\"offset\":9437184") == std::string::npos,
          "foreign addresses never become callees");
    const std::string loose = (root / "loose").string();
    WriteFakeElf(elf, 0x1000000);
    Check(Export({"qtrace", "export", trace, "-o", loose, "--image", elf}) == 0 &&
              ReadBytes(Segment(loose) / "trace.row").size() == 17 * 64,
          "a larger image keeps the row");

    std::printf("== damaged input ==\n");
    const std::vector<uint8_t> whole = ReadBytes(trace);
    const std::string cut = (root / "cut.bin").string();
    FILE* f = std::fopen(cut.c_str(), "wb");
    std::fwrite(whole.data(), 1, whole.size() - 5, f);  // inside the last End record
    std::fclose(f);
    const std::string cut_engine = (root / "cut-engine").string();
    Check(Export({"qtrace", "export", cut, "-o", cut_engine}) == 0,
          "a cut trace still exports its complete records");
    const std::vector<uint8_t> cut_flat = ReadBytes(Segment(cut_engine) / "callgraph.row");
    Check(Same(GetRow(cut_flat, 1), {2, 0, 0, kTarget, 0, 10, 18, 9}),
          "the invocation whose End was lost is marked no-return  " +
              Show(GetRow(cut_flat, 1)));
    Check(Export({"qtrace", "export", cut, "-o", cut_engine, "--strict"}) == 1,
          "--strict rejects a cut trace");

    std::printf("== output directory guard ==\n");
    const std::string foreign = (root / "not-an-engine").string();
    fs::create_directories(foreign, ec);
    const std::string keep = foreign + "/keep.txt";
    f = std::fopen(keep.c_str(), "w");
    std::fputs("keep", f);
    std::fclose(f);
    Check(Export({"qtrace", "export", trace, "-o", foreign}) == 2 && fs::exists(keep),
          "export refuses to wipe a directory that is not an engine");
    Check(Export({"qtrace", "export", trace, "-o", foreign, "--force"}) == 0 &&
              !fs::exists(keep),
          "--force wipes it");
}

}  // namespace

int main() {
    TestEngines();
    if (g_fail != 0) std::printf("%d FAILED\n", g_fail);
    else std::printf("all export tests passed\n");
    return g_fail == 0 ? 0 : 1;
}
