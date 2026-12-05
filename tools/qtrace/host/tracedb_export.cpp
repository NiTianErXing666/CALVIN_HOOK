// QTRB -> xdec tracedb (v6) exporter.
//
// xdec's `decompile --engine <dir>` lifts exactly the control flow covered by
// a "tracedb" engine: trace.row lists executed PCs (module offsets),
// callgraph.row marks one invocation, flow.row records authoritative branch
// outcomes. qtrace already records every executed instruction and the branch
// taken, so the whole engine is a pure offline transformation.
//
// The hooked function executes its relocated first instruction(s) from the
// hook trampoline; those rows are mapped back onto the function entry so the
// coverage matches the on-disk .so (which still has the original instruction).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// QTRB reader (only the records the exporter needs).

struct Meta {
    uint8_t version = 0;
    uint32_t pid = 0;
    uint32_t tid = 0;
    std::string module, target, signature;
    uint64_t module_base = 0;
    uint64_t tramp = 0;
    uint32_t target_off = 0;
    uint32_t patch_insns = 0;
    bool ok = false;
};

struct Insn {
    uint32_t call = 0;  // writer's cumulative instruction counter (unused here)
    uint64_t pc = 0;
    std::string symbol;
    std::string asm_text;
    uint8_t flags = 0;
};

struct ThreadTrace {
    std::string path;
    Meta meta;
    std::vector<Insn> insns;
    // End records close an invocation. `end_insn[i]` is the number of insn
    // records seen when the i-th End was written, so an invocation is the
    // half-open range (end_insn[i-1], end_insn[i]). A trailing range with no
    // End is a call that was still running when the trace was flushed.
    std::vector<size_t> end_insn;
    std::vector<std::string> end_reason;
};

struct Reader {
    FILE* f = nullptr;
    std::vector<std::string> strings{std::string()};
    bool ok = true;

    bool Read(void* p, size_t n) {
        if (!ok || fread(p, 1, n, f) != n) {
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
    void SetStr(uint32_t id, const std::string& s) {
        if (strings.size() <= id) strings.resize(id + 1);
        strings[id] = s;
    }
};

bool ReadTrace(const std::string& path, ThreadTrace* out, std::string* err) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        *err = "cannot open '" + path + "'";
        return false;
    }
    char magic[4] = {0};
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "QTRB", 4) != 0) {
        fclose(f);
        *err = "'" + path + "' is not a QTRB trace";
        return false;
    }
    Reader r;
    r.f = f;
    out->path = path;
    uint8_t kind = 0;
    bool saw_meta = false;
    while (r.U8(&kind)) {
        switch (kind) {
            case 0: {  // meta
                uint8_t ver = 0;
                uint16_t reserved = 0;
                uint32_t pid = 0, tid = 0;
                std::string module, target, sig, modules;
                if (!r.U8(&ver) || !r.U16(&reserved) || !r.U32(&pid) || !r.U32(&tid) ||
                    !r.Str(&module) || !r.Str(&target) || !r.Str(&sig) || !r.Str(&modules)) {
                    goto truncated;
                }
                Meta& m = out->meta;
                m.version = ver;
                m.pid = pid;
                m.tid = tid;
                m.module = module;
                m.target = target;
                m.signature = sig;
                if (ver >= 2) {
                    if (!r.U64(&m.module_base) || !r.U64(&m.tramp) || !r.U32(&m.target_off) ||
                        !r.U32(&m.patch_insns)) {
                        goto truncated;
                    }
                }
                m.ok = true;
                saw_meta = true;
                break;
            }
            case 1: {  // interned string
                uint32_t id = 0;
                std::string s;
                if (!r.U32(&id) || !r.Str(&s)) goto truncated;
                r.SetStr(id, s);
                break;
            }
            case 2: {  // insn
                Insn ins;
                uint32_t sym = 0, asm_id = 0;
                uint8_t nchg = 0;
                if (!r.U32(&ins.call) || !r.U64(&ins.pc) || !r.U32(&sym) ||
                    !r.U32(&asm_id) || !r.U8(&nchg)) {
                    goto truncated;
                }
                for (uint8_t i = 0; i < nchg; i++) {
                    uint8_t reg = 0;
                    uint64_t before = 0, after = 0;
                    if (!r.U8(&reg) || !r.U64(&before) || !r.U64(&after)) goto truncated;
                }
                if (!r.U8(&ins.flags)) goto truncated;
                ins.symbol = r.S(sym);
                ins.asm_text = r.S(asm_id);
                out->insns.push_back(std::move(ins));
                break;
            }
            case 3: {  // mem: not needed by tracedb
                uint32_t n = 0, size = 0;
                uint8_t op = 0, has_value = 0;
                uint64_t addr = 0, value = 0;
                std::string text;
                if (!r.U32(&n) || !r.U8(&op) || !r.U64(&addr) || !r.U32(&size) ||
                    !r.U8(&has_value) || !r.U64(&value) || !r.Str(&text)) {
                    goto truncated;
                }
                break;
            }
            case 4: {  // call: BL/BLR args are not needed by tracedb
                uint32_t n = 0, sym = 0;
                uint64_t pc = 0, target = 0;
                uint64_t args[8] = {0};
                uint8_t nstr = 0;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U64(&target) || !r.U32(&sym)) {
                    goto truncated;
                }
                for (int i = 0; i < 8; i++) {
                    if (!r.U64(&args[i])) goto truncated;
                }
                if (!r.U8(&nstr)) goto truncated;
                for (uint8_t i = 0; i < nstr; i++) {
                    uint8_t idx = 0;
                    std::string text;
                    if (!r.U8(&idx) || !r.Str(&text)) goto truncated;
                }
                break;
            }
            case 5: {  // ret
                uint32_t n = 0;
                uint64_t pc = 0, x0 = 0;
                uint8_t has_q0 = 0;
                std::string text;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U64(&x0) || !r.U8(&has_q0)) {
                    goto truncated;
                }
                if (has_q0) {
                    uint64_t q0[2];
                    if (!r.U64(&q0[0]) || !r.U64(&q0[1])) goto truncated;
                }
                if (!r.Str(&text)) goto truncated;
                break;
            }
            case 6: {  // jni args
                uint32_t n = 0;
                uint16_t count = 0;
                if (!r.U32(&n) || !r.U16(&count)) goto truncated;
                for (uint16_t i = 0; i < count; i++) {
                    uint8_t index = 0, type = 0;
                    std::string text;
                    if (!r.U8(&index) || !r.U8(&type) || !r.Str(&text)) goto truncated;
                }
                break;
            }
            case 7: {  // jni return
                uint32_t n = 0;
                std::string text;
                if (!r.U32(&n) || !r.Str(&text)) goto truncated;
                break;
            }
            case 8: {  // end: closes the current invocation
                uint32_t reason_id = 0;
                uint64_t insns = 0, ret = 0;
                std::string text;
                if (!r.U32(&reason_id) || !r.U64(&insns) || !r.U64(&ret) || !r.Str(&text)) {
                    goto truncated;
                }
                out->end_insn.push_back(out->insns.size());
                out->end_reason.push_back(r.S(reason_id));
                break;
            }
            case 9: {  // truncation marker
                uint64_t total = 0;
                if (!r.U64(&total)) goto truncated;
                break;
            }
            default:
                goto done;
        }
    }
truncated:
done:
    fclose(f);
    if (!saw_meta) {
        *err = "'" + path + "' has no meta record";
        return false;
    }
    if (out->meta.version < 2) {
        *err = "'" + path +
               "' is QTRB v1 (no module base); re-trace with the current libqtrace";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Writer helpers.

void Put32(std::vector<uint8_t>* v, uint32_t x) {
    for (int i = 0; i < 4; i++) v->push_back(static_cast<uint8_t>(x >> (8 * i)));
}

std::string Mnemonic(const std::string& asm_text) {
    size_t start = asm_text.find_first_not_of(" \t");
    if (start == std::string::npos) return "?";
    size_t end = asm_text.find_first_of(" \t,", start);
    if (end == std::string::npos) end = asm_text.size();
    return asm_text.substr(start, end - start);
}

// Classifies a control-transfer instruction for FlowRow::kind.
uint8_t FlowKindOf(const std::string& mnemonic) {
    if (mnemonic.rfind("b.", 0) == 0 || mnemonic == "cbz" || mnemonic == "cbnz" ||
        mnemonic == "tbz" || mnemonic == "tbnz") {
        return 1;  // ConditionalBranch
    }
    if (mnemonic == "br" || mnemonic == "braa" || mnemonic == "brab" ||
        mnemonic == "brx" || mnemonic == "ret") {
        return 2;  // IndirectBranch
    }
    return 0;  // DirectBranch (b)
}

bool IsBranchMnemonic(const std::string& mnemonic) {
    return mnemonic == "b" || mnemonic.rfind("b.", 0) == 0 || mnemonic == "cbz" ||
           mnemonic == "cbnz" || mnemonic == "tbz" || mnemonic == "tbnz" ||
           mnemonic == "br" || mnemonic == "braa" || mnemonic == "brab" ||
           mnemonic == "brx" || mnemonic == "ret";
}

bool WriteRows(const fs::path& path, const std::vector<uint8_t>& bytes, std::string* err) {
    FILE* f = fopen(path.string().c_str(), "wb");
    if (f == nullptr) {
        *err = "cannot create '" + path.string() + "'";
        return false;
    }
    if (!bytes.empty() && fwrite(bytes.data(), 1, bytes.size(), f) != bytes.size()) {
        fclose(f);
        *err = "cannot write '" + path.string() + "'";
        return false;
    }
    fclose(f);
    return true;
}

struct ExportStats {
    uint64_t insns = 0;
    uint64_t calls = 0;
    uint64_t flows = 0;
    uint64_t skipped = 0;
};

bool ExportThread(const ThreadTrace& trace, uint32_t thread_id, const fs::path& root,
                  uint64_t image_base, std::map<std::string, uint32_t>* mnemonic_ids,
                  ExportStats* stats, std::string* err) {
    const Meta& m = trace.meta;
    const uint64_t base = m.module_base;
    const uint64_t tramp = m.tramp;
    const uint32_t patch = m.patch_insns != 0 ? m.patch_insns : 1;
    if (base == 0) {
        *err = "trace '" + trace.path + "' has no module base";
        return false;
    }

    // Invocations are delimited by End records: the traced function's
    // instructions are contiguous per invocation, and calls it makes execute
    // natively (they never enter this stream).
    std::vector<std::pair<size_t, size_t>> segments;  // [begin, end) in insns
    std::vector<bool> returned;
    size_t start = 0;
    for (size_t i = 0; i < trace.end_insn.size(); i++) {
        segments.push_back({start, trace.end_insn[i]});
        returned.push_back(trace.end_reason[i] == "return");
        start = trace.end_insn[i];
    }
    if (start < trace.insns.size()) {
        segments.push_back({start, trace.insns.size()});
        returned.push_back(false);  // still running when the trace was flushed
    }

    std::vector<uint8_t> trace_bytes, call_bytes, flow_bytes;
    uint64_t next_trace_id = 1;
    uint64_t next_call_id = 1;

    for (size_t seg = 0; seg < segments.size(); seg++) {
        struct Mapped {
            uint64_t offset;
            const Insn* insn;
            uint64_t trace_id;
        };
        std::vector<Mapped> mapped;
        mapped.reserve(segments[seg].second - segments[seg].first);
        for (size_t idx = segments[seg].first; idx < segments[seg].second; idx++) {
            const Insn* ins = &trace.insns[idx];
            uint64_t offset = 0;
            const bool in_tramp =
                tramp != 0 && ins->pc >= tramp && ins->pc < tramp + 64;
            if (in_tramp) {
                const uint64_t slot = (ins->pc - tramp) / 4;
                if (slot >= patch) {
                    stats->skipped++;  // generated branch back to the body
                    continue;
                }
                offset = m.target_off + slot * 4;
            } else if (ins->pc >= base) {
                offset = ins->pc - base;
            } else {
                stats->skipped++;
                continue;
            }
            mapped.push_back({offset, ins, next_trace_id++});
        }
        if (mapped.empty()) continue;

        const uint64_t enter_id = mapped.front().trace_id;
        const uint64_t exit_id = mapped.back().trace_id + 1;
        ++stats->calls;

        {
            std::vector<uint8_t> row(64, 0);
            const auto put = [&](size_t at, uint64_t x) {
                for (int i = 0; i < 8; i++) row[at + i] = static_cast<uint8_t>(x >> (8 * i));
            };
            put(0, next_call_id++);
            put(8, 0);                       // parentCallId
            put(16, 0);                             // callerEntry
            put(24, image_base + m.target_off);     // calleeTarget (image VA)
            put(32, 0);                             // callsitePc
            put(40, enter_id);
            put(48, exit_id);
            row[56] = 0;  // depth
            // bit 0: indirect (calleeTarget is the anchor), bit 3: no return.
            row[60] = static_cast<uint8_t>(1u | (returned[seg] ? 0u : 8u));
            call_bytes.insert(call_bytes.end(), row.begin(), row.end());
        }

        for (size_t i = 0; i < mapped.size(); i++) {
            const Mapped& cur = mapped[i];
            const std::string mnemonic = Mnemonic(cur.insn->asm_text);
            uint32_t& mid = (*mnemonic_ids)[mnemonic];
            if (mid == 0) mid = static_cast<uint32_t>(mnemonic_ids->size());

            std::vector<uint8_t> row(64, 0);
            const auto put = [&](size_t at, uint64_t x) {
                for (int j = 0; j < 8; j++) row[at + j] = static_cast<uint8_t>(x >> (8 * j));
            };
            put(0, cur.trace_id);
            put(8, cur.offset);
            put(16, static_cast<uint64_t>(cur.trace_id));  // timestamp
            const uint32_t mnemonic_id = mid;
            row[24] = static_cast<uint8_t>(mnemonic_id);
            row[25] = static_cast<uint8_t>(mnemonic_id >> 8);
            row[26] = static_cast<uint8_t>(mnemonic_id >> 16);
            row[27] = static_cast<uint8_t>(mnemonic_id >> 24);
            put(56, cur.trace_id);  // globalEventId
            trace_bytes.insert(trace_bytes.end(), row.begin(), row.end());
            ++stats->insns;

            if (i + 1 == mapped.size()) continue;
            if (cur.insn->flags & 0x03) continue;  // calls and returns cross the body
            const Mapped& next = mapped[i + 1];
            // xdec rebuilds the CFG from observed successors only, so a
            // conditional branch needs a row even when its not-taken arm is
            // the fall-through (target = pc + 4).
            if (next.offset == cur.offset + 4 && !IsBranchMnemonic(mnemonic)) continue;
            std::vector<uint8_t> flow(40, 0);
            const auto putf = [&](size_t at, uint64_t x) {
                for (int j = 0; j < 8; j++) flow[at + j] = static_cast<uint8_t>(x >> (8 * j));
            };
            putf(0, cur.trace_id);
            putf(8, cur.trace_id);
            putf(16, cur.offset);
            putf(24, next.offset);
            flow[32] = FlowKindOf(mnemonic);
            flow_bytes.insert(flow_bytes.end(), flow.begin(), flow.end());
            ++stats->flows;
        }
    }

    if (trace_bytes.empty()) {
        *err = "trace '" + trace.path + "' contains no instructions";
        return false;
    }
    const fs::path seg = root / "threads" / ("thr_" + [&] {
        char b[16];
        snprintf(b, sizeof(b), "%08u", thread_id);
        return std::string(b);
    }()) / "segments" / "seg_00000000";
    std::error_code ec;
    fs::create_directories(seg, ec);
    if (ec) {
        *err = "cannot create '" + seg.string() + "': " + ec.message();
        return false;
    }
    if (!WriteRows(seg / "trace.row", trace_bytes, err) ||
        !WriteRows(seg / "callgraph.row", call_bytes, err) ||
        !WriteRows(seg / "flow.row", flow_bytes, err)) {
        return false;
    }

    // Segment metadata is written by the caller (it needs the totals).
    stats->insns = trace_bytes.size() / 64;
    stats->flows = flow_bytes.size() / 40;
    return true;
}

}  // namespace

// qtrace export <trace.bin>... -o <engine-dir>
int CommandExportDb(int argc, char** argv) {
    std::vector<std::string> inputs;
    std::string out_dir;
    uint64_t image_base = 0;
    for (int i = 2; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "-o" || a == "--out") {
            if (i + 1 >= argc) {
                fprintf(stderr, "export: -o needs a directory\n");
                return 2;
            }
            out_dir = argv[++i];
        } else if (a == "--image-base") {
            if (i + 1 >= argc) {
                fprintf(stderr, "export: --image-base needs a value\n");
                return 2;
            }
            image_base = strtoull(argv[++i], nullptr, 0);
        } else if (!a.empty() && a[0] == '-') {
            fprintf(stderr, "export: unknown option '%s'\n", a.c_str());
            return 2;
        } else {
            inputs.push_back(a);
        }
    }
    if (inputs.empty() || out_dir.empty()) {
        fprintf(stderr,
                "usage: qtrace export <trace.bin>... -o <tracedb-dir> "
                "[--image-base 0x...]\n");
        return 2;
    }

    std::error_code ec;
    fs::remove_all(out_dir, ec);
    fs::create_directories(fs::path(out_dir) / "dicts", ec);

    std::map<std::string, uint32_t> mnemonic_ids{{"?", 0}};
    std::set<uint32_t> used_threads;
    std::string manifest = "{\"version\":6,\"threads\":[";
    bool first_thread = true;
    uint32_t next_thread = 1;
    uint64_t total_insns = 0, total_flows = 0, total_calls = 0, total_skipped = 0;
    int failed = 0;

    for (const std::string& input : inputs) {
        ThreadTrace trace;
        std::string err;
        if (!ReadTrace(input, &trace, &err)) {
            fprintf(stderr, "export: %s\n", err.c_str());
            failed++;
            continue;
        }
        uint32_t thread_id = trace.meta.tid;
        if (thread_id == 0 || used_threads.count(thread_id) != 0) {
            while (used_threads.count(next_thread) != 0) next_thread++;
            thread_id = next_thread++;
        }
        used_threads.insert(thread_id);

        ExportStats stats;
        const fs::path before = fs::path(out_dir);
        if (!ExportThread(trace, thread_id, before, image_base, &mnemonic_ids, &stats,
                          &err)) {
            fprintf(stderr, "export: %s\n", err.c_str());
            failed++;
            continue;
        }
        total_insns += stats.insns;
        total_calls += stats.calls;
        total_flows += stats.flows;
        total_skipped += stats.skipped;

        if (!first_thread) manifest += ",";
        first_thread = false;
        char seg[256];
        snprintf(seg, sizeof(seg),
                 "{\"thread_id\":%u,\"segments\":[{\"id\":0,\"min_trace_id\":1,"
                 "\"max_trace_id\":%llu,\"n_trace\":%llu,\"n_callgraph\":%llu,"
                 "\"n_flow\":%llu}]}",
                 thread_id, static_cast<unsigned long long>(stats.insns),
                 static_cast<unsigned long long>(stats.insns),
                 static_cast<unsigned long long>(stats.calls),
                 static_cast<unsigned long long>(stats.flows));
        manifest += seg;
        fprintf(stderr,
                "export: %s -> thread %u: %llu insns, %llu invocations, %llu flow rows "
                "(%llu trampoline rows skipped)\n",
                input.c_str(), thread_id, static_cast<unsigned long long>(stats.insns),
                static_cast<unsigned long long>(stats.calls),
                static_cast<unsigned long long>(stats.flows),
                static_cast<unsigned long long>(stats.skipped));
    }
    if (failed != 0) {
        fprintf(stderr, "export: %d input(s) failed\n", failed);
        return 1;
    }

    manifest += "]}";
    FILE* mf = fopen((fs::path(out_dir) / "manifest.json").string().c_str(), "wb");
    if (mf == nullptr || fwrite(manifest.data(), 1, manifest.size(), mf) != manifest.size()) {
        if (mf != nullptr) fclose(mf);
        fprintf(stderr, "export: cannot write manifest.json\n");
        return 1;
    }
    fclose(mf);

    // mnemonic.dict: u32 magic, u32 version, u32 count, then u32 len + bytes.
    std::vector<std::string> mnemonics(mnemonic_ids.size());
    for (const auto& [name, id] : mnemonic_ids) {
        if (id < mnemonics.size()) mnemonics[id] = name;
    }
    std::vector<uint8_t> dict;
    Put32(&dict, 0x43494454u);
    Put32(&dict, 1);
    Put32(&dict, static_cast<uint32_t>(mnemonics.size()));
    for (const std::string& name : mnemonics) {
        Put32(&dict, static_cast<uint32_t>(name.size()));
        dict.insert(dict.end(), name.begin(), name.end());
    }
    std::string err;
    if (!WriteRows(fs::path(out_dir) / "dicts" / "mnemonic.dict", dict, &err)) {
        fprintf(stderr, "export: %s\n", err.c_str());
        return 1;
    }

    fprintf(stderr,
            "export: wrote %s (threads=%zu, insns=%llu, invocations=%llu, flows=%llu, "
            "skipped=%llu)\n",
            out_dir.c_str(), used_threads.size(),
            static_cast<unsigned long long>(total_insns),
            static_cast<unsigned long long>(total_calls),
            static_cast<unsigned long long>(total_flows),
            static_cast<unsigned long long>(total_skipped));
    return 0;
}
