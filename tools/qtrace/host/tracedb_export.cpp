// QTRB -> xdec tracedb (v6) exporter.
//
// xdec's `decompile --engine <dir>` lifts exactly the control flow covered by
// a "tracedb" engine: trace.row lists executed PCs (module offsets),
// callgraph.row marks invocations, flow.row records authoritative branch
// outcomes. qtrace already records every executed instruction and the branch
// taken, so the whole engine is a pure offline transformation.
//
// The hooked function executes its relocated first instruction(s) from the
// hook trampoline; those rows are mapped back onto the function entry so the
// coverage matches the on-disk .so (which still has the original instruction).
//
// --calls additionally writes a second engine, <dir>.calls, whose callgraph
// holds one nested frame per call into the traced module. xdec selects a
// function's coverage by calleeTarget, so a single trace of an exported
// wrapper is enough to decompile the helpers it calls (a VM interpreter,
// typically): no second device pass hooked at the callee's offset.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "../device/trace_format.h"

namespace {

namespace fs = std::filesystem;

// CallGraphRow::flags
constexpr uint8_t kFlagIndirect = 1;
constexpr uint8_t kFlagNoReturn = 8;
// The hook engine's trampoline is never larger (device/common.h).
constexpr uint64_t kTrampolineBytes = 64;
// Nested frames are numbered above this base so that the flat engine's call
// ids (1, 2, 3, ...) do not depend on whether --calls was given.
constexpr uint64_t kNestedIdBase = 1ull << 32;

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

// One executed instruction. Traces run to tens of millions of rows, so this
// holds no strings: the mnemonic is an index into ThreadTrace::mnemonics.
struct Insn {
    uint64_t pc = 0;
    uint64_t call_target = 0;  // target of the CALL record that follows, else 0
    uint64_t block = 0;        // start of the block record it came from (0: instruction record)
    uint64_t seq = 0;          // that record's n: adjacent blocks differ by 1 (0: instruction record)
    uint32_t mnemonic = 0;
    uint8_t flags = 0;
};

struct ThreadTrace {
    std::string path;
    Meta meta;
    std::vector<Insn> insns;
    std::vector<std::string> mnemonics;
    std::unordered_map<std::string, uint32_t> mnemonic_ids;
    // End records close an invocation. `end_insn[i]` is the number of insn
    // records seen when the i-th End was written, so an invocation is the
    // half-open range (end_insn[i-1], end_insn[i]). A trailing range with no
    // End is a call that was still running when the trace was flushed.
    std::vector<size_t> end_insn;
    std::vector<std::string> end_reason;
    uint64_t blocks = 0;  // BLOCK records (trace.granularity = block), expanded into insns
    size_t last_block_begin = 0;  // insns index where the last expanded block's rows start
    std::unordered_map<uint64_t, uint32_t> block_runs;  // block start pc -> entries seen
    long damaged_at = -1;  // file offset where decoding stopped early
    int unknown_kind = -1;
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
        *v = Rd64(b);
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

    static uint64_t Rd64(const uint8_t* p) {
        uint64_t x = 0;
        for (int i = 0; i < 8; i++) x |= static_cast<uint64_t>(p[i]) << (8 * i);
        return x;
    }
};

uint16_t Rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t Rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
// The bytes of an ELF64 image, addressed by virtual address. Block-granularity
// traces name the blocks that ran; the instructions come from here.
struct ImageBytes {
    std::vector<uint8_t> data;
    std::vector<std::pair<std::pair<uint64_t, uint64_t>, uint64_t>> loads;  // (vaddr, filesz, offset)

    bool Load(const char* path) {
        FILE* f = fopen(path, "rb");
        if (f == nullptr) return false;
        data.clear();
        uint8_t buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) != 0) data.insert(data.end(), buf, buf + n);
        fclose(f);
        const uint8_t* eh = data.data();
        if (data.size() < 64 || memcmp(eh, "\x7f" "ELF", 4) != 0 || eh[4] != 2) {
            return false;
        }
        const uint64_t phoff = Reader::Rd64(eh + 32);
        const uint16_t phentsize = Rd16(eh + 54);
        const uint16_t phnum = Rd16(eh + 56);
        for (uint16_t i = 0; i < phnum && phentsize >= 56; i++) {
            const size_t at = static_cast<size_t>(phoff + static_cast<uint64_t>(i) * phentsize);
            if (at + 56 > data.size()) break;
            const uint8_t* ph = data.data() + at;
            if (Rd32(ph) != 1 /* PT_LOAD */) continue;
            loads.push_back({{Reader::Rd64(ph + 16), Reader::Rd64(ph + 32)},
                             Reader::Rd64(ph + 8)});
        }
        return !loads.empty();
    }

    template <typename T>
    bool Read(uint64_t vaddr, T* out) const {
        for (const auto& l : loads) {
            if (vaddr >= l.first.first && vaddr + sizeof(T) <= l.first.first + l.first.second) {
                std::memcpy(out, data.data() + l.second + (vaddr - l.first.first), sizeof(T));
                return true;
            }
        }
        return false;
    }
};

// The mnemonic of an AArch64 control transfer, or nullptr for any other
// instruction: all a tracedb needs to know about an instruction it did not
// see a record for.
const char* ControlMnemonic(uint32_t ins) {
    static const char* const kCond[16] = {
        "b.eq", "b.ne", "b.hs", "b.lo", "b.mi", "b.pl", "b.vs", "b.vc",
        "b.hi", "b.ls", "b.ge", "b.lt", "b.gt", "b.le", "b.al", "b.nv"};
    if ((ins & 0xFC000000u) == 0x14000000u) return "b";
    if ((ins & 0xFC000000u) == 0x94000000u) return "bl";
    if ((ins & 0xFF000010u) == 0x54000000u) return kCond[ins & 0xF];
    if ((ins & 0x7E000000u) == 0x34000000u) return (ins & 0x01000000u) ? "cbnz" : "cbz";
    if ((ins & 0x7E000000u) == 0x36000000u) return (ins & 0x01000000u) ? "tbnz" : "tbz";
    if ((ins & 0xFFFFFC1Fu) == 0xD61F0000u) return "br";
    if ((ins & 0xFEFFF800u) == 0xD61F0800u) return (ins & 0x00008000u) ? "brab" : "braa";
    if ((ins & 0xFFFFFC1Fu) == 0xD63F0000u) return "blr";
    if ((ins & 0xFEFFF800u) == 0xD63F0800u) return (ins & 0x00008000u) ? "blrab" : "blraa";
    if ((ins & 0xFFFFFC1Fu) == 0xD65F0000u) return "ret";
    if ((ins & 0xFFFFFBFFu) == 0xD65F0BFFu) return (ins & 0x00000400u) ? "retab" : "retaa";
    return nullptr;
}


uint32_t InternMnemonic(ThreadTrace* t, const std::string& m) {
    const auto it = t->mnemonic_ids.find(m);
    if (it != t->mnemonic_ids.end()) return it->second;
    t->mnemonics.push_back(m);
    const uint32_t id = static_cast<uint32_t>(t->mnemonics.size() - 1);
    t->mnemonic_ids.emplace(m, id);
    return id;
}

std::string Mnemonic(const std::string& asm_text) {
    size_t start = asm_text.find_first_not_of(" \t");
    if (start == std::string::npos) return "?";
    size_t end = asm_text.find_first_of(" \t,", start);
    if (end == std::string::npos) end = asm_text.size();
    return asm_text.substr(start, end - start);
}

struct ExportOptions {
    uint64_t image_base = 0;
    uint64_t module_end = 0;  // exclusive; 0 = unknown (rows of other modules are kept)
    bool nested_calls = false;
    const ImageBytes* image = nullptr;  // the module, for block-granularity traces
    uint32_t sample_blocks = 0;         // expand a block fully this many times (0 = always)
};

bool ReadTrace(const std::string& path, ThreadTrace* out, std::string* err,
               const ExportOptions* opts) {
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
        using qtrace::trace::kBlock;
        using qtrace::trace::kCall;
        using qtrace::trace::kEnd;
        using qtrace::trace::kInsn;
        using qtrace::trace::kInsnCall;
        using qtrace::trace::kJni;
        using qtrace::trace::kJniRet;
        using qtrace::trace::kMem;
        using qtrace::trace::kMemPc;
        using qtrace::trace::kMeta;
        using qtrace::trace::kRet;
        using qtrace::trace::kStr;
        using qtrace::trace::kTrunc;
        switch (kind) {
            case kMeta: {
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
            case kStr: {
                uint32_t id = 0;
                std::string s;
                if (!r.U32(&id) || !r.Str(&s)) goto truncated;
                r.SetStr(id, s);
                break;
            }
            case kInsn: {
                Insn ins;
                uint32_t n = 0, sym = 0, asm_id = 0;
                uint8_t nchg = 0;
                if (!r.U32(&n) || !r.U64(&ins.pc) || !r.U32(&sym) || !r.U32(&asm_id) ||
                    !r.U8(&nchg)) {
                    goto truncated;
                }
                for (uint8_t i = 0; i < nchg; i++) {
                    uint8_t reg = 0;
                    uint64_t before = 0, after = 0;
                    if (!r.U8(&reg) || !r.U64(&before) || !r.U64(&after)) goto truncated;
                }
                if (!r.U8(&ins.flags)) goto truncated;
                // Interned strings precede their first use, so the text is
                // already known here.
                ins.mnemonic = InternMnemonic(out, Mnemonic(r.S(asm_id)));
                out->insns.push_back(ins);
                break;
            }
            case kBlock: {  // one basic block: expand it into instruction rows
                uint32_t n = 0;
                uint64_t pc = 0, end = 0;
                uint8_t nchg = 0;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U64(&end) || !r.U8(&nchg)) goto truncated;
                for (uint8_t i = 0; i < nchg; i++) {
                    uint8_t reg = 0;
                    uint64_t before = 0, after = 0;
                    if (!r.U8(&reg) || !r.U64(&before) || !r.U64(&after)) goto truncated;
                }
                if (opts == nullptr || opts->image == nullptr) {
                    *err = "'" + path + "' is a block-granularity trace: pass --image "
                           "(the instructions are read from the module)";
                    fclose(f);
                    return false;
                }
                const Meta& m = out->meta;
                const uint32_t patch = m.patch_insns != 0 ? m.patch_insns : 1;
                uint32_t& runs = out->block_runs[pc];
                // --sample-blocks N: a block's first N executions are expanded,
                // later ones are left out. Coverage and CFG edges only need
                // each block and each transition once; no row is written
                // across the gap that leaves (the seq rule below).
                const bool thin = opts->sample_blocks != 0 && runs >= opts->sample_blocks;
                runs++;
                out->blocks++;
                std::vector<Insn> rows;
                for (uint64_t a = pc; a + 4 <= end; a += 4) {
                    uint64_t offset = 0;
                    if (m.tramp != 0 && a >= m.tramp && a < m.tramp + kTrampolineBytes) {
                        const uint64_t slot = (a - m.tramp) / 4;
                        if (slot >= patch) break;  // generated branch back to the body
                        offset = m.target_off + slot * 4;
                    } else if (a >= m.module_base) {
                        offset = a - m.module_base;
                        if (opts->module_end != 0 && offset >= opts->module_end) {
                            continue;  // another image: no offset in this one
                        }
                    } else {
                        break;
                    }
                    uint32_t word = 0;
                    if (!opts->image->Read(offset, &word)) break;
                    Insn ins;
                    ins.pc = a;
                    ins.block = pc;
                    ins.seq = n;
                    const char* ctl = ControlMnemonic(word);
                    ins.mnemonic = InternMnemonic(out, ctl != nullptr ? ctl : "op");
                    if (ctl != nullptr) {
                        if (ctl[0] == 'b' && ctl[1] == 'l' && (ctl[2] == 0 || ctl[2] == 'r')) {
                            ins.flags |= qtrace::trace::kInsnCall;
                            if (ctl[2] == 0) {  // bl: pc-relative target
                                const int64_t imm = static_cast<int32_t>(word << 6) >> 6;
                                ins.call_target = a + (imm << 2);
                            }
                        } else if (ctl[0] == 'r') {
                            ins.flags |= qtrace::trace::kInsnRet;
                        }
                    }
                    rows.push_back(ins);
                }
                if (thin) break;
                if (rows.empty() && m.tramp != 0 && pc >= m.tramp && pc < m.tramp + kTrampolineBytes) {
                    // The trampoline's branch back: nothing to write, and it
                    // must not open a gap between the entry row and the body.
                    for (size_t k = out->last_block_begin; k < out->insns.size(); k++) {
                        if (out->insns[k].seq + 1 == n) out->insns[k].seq = n;
                    }
                    break;
                }
                out->last_block_begin = out->insns.size();
                out->insns.insert(out->insns.end(), rows.begin(), rows.end());
                break;
            }
            case kMem: {  // memory values are not part of a tracedb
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
            case kMemPc: {  // block-granularity memory: not part of a tracedb
                uint64_t pc = 0, addr = 0, value = 0;
                uint32_t size = 0;
                uint8_t op = 0, has_value = 0;
                if (!r.U64(&pc) || !r.U8(&op) || !r.U64(&addr) || !r.U32(&size) ||
                    !r.U8(&has_value) || !r.U64(&value)) {
                    goto truncated;
                }
                break;
            }
            case kCall: {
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
                // The CALL record directly follows the instruction row it
                // describes (both are written in the same POSTINST callback).
                if (!out->insns.empty() && (out->insns.back().flags & kInsnCall)) {
                    out->insns.back().call_target = target;
                }
                break;
            }
            case kRet: {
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
            case kJni: {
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
            case kJniRet: {
                uint32_t n = 0;
                std::string text;
                if (!r.U32(&n) || !r.Str(&text)) goto truncated;
                break;
            }
            case kEnd: {  // closes the current invocation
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
            case kTrunc: {
                uint64_t total = 0;
                if (!r.U64(&total)) goto truncated;
                break;
            }
            default:
                // A record kind this exporter predates: nothing after it can
                // be located, but the rows before it are still valid.
                out->unknown_kind = kind;
                goto done;
        }
    }
    goto done;
truncated:
    out->damaged_at = ftell(f);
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
// Little-endian helpers and image extent.

uint64_t Rd64(const uint8_t* p) { return Reader::Rd64(p); }

void Put(std::vector<uint8_t>* v, size_t at, uint64_t x) {
    for (int i = 0; i < 8; i++) (*v)[at + i] = static_cast<uint8_t>(x >> (8 * i));
}

void Put32(std::vector<uint8_t>* v, uint32_t x) {
    for (int i = 0; i < 4; i++) v->push_back(static_cast<uint8_t>(x >> (8 * i)));
}

// Exclusive end of the PT_LOAD segments of an ELF64 image (image-relative), or
// 0 when the file is not an ELF64.
uint64_t ElfImageEnd(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return 0;
    uint8_t eh[64] = {0};
    uint64_t end = 0;
    if (fread(eh, 1, sizeof(eh), f) == sizeof(eh) && memcmp(eh, "\x7f" "ELF", 4) == 0 &&
        eh[4] == 2 /* ELFCLASS64 */ && eh[5] == 1 /* little endian */) {
        const uint64_t phoff = Reader::Rd64(eh + 32);
        const uint16_t phentsize = Rd16(eh + 54);
        const uint16_t phnum = Rd16(eh + 56);
        std::vector<uint8_t> ph(phentsize);
        for (uint16_t i = 0; i < phnum && phentsize >= 56; i++) {
            if (fseeko(f, static_cast<off_t>(phoff + static_cast<uint64_t>(i) * phentsize),
                       SEEK_SET) != 0 ||
                fread(ph.data(), 1, phentsize, f) != phentsize) {
                break;
            }
            if (Rd32(ph.data()) != 1 /* PT_LOAD */) continue;
            end = std::max(end, Reader::Rd64(ph.data() + 16) + Reader::Rd64(ph.data() + 40));
        }
    }
    fclose(f);
    return end;
}

// ---------------------------------------------------------------------------
// Row and file helpers.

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

void AppendCallRow(std::vector<uint8_t>* out, uint64_t id, uint64_t parent,
                   uint64_t caller_entry, uint64_t callee, uint64_t callsite,
                   uint64_t enter, uint64_t exit, uint32_t depth, uint8_t flags) {
    const size_t at = out->size();
    out->resize(at + 64, 0);
    Put(out, at + 0, id);
    Put(out, at + 8, parent);
    Put(out, at + 16, caller_entry);
    Put(out, at + 24, callee);
    Put(out, at + 32, callsite);
    Put(out, at + 40, enter);
    Put(out, at + 48, exit);
    (*out)[at + 56] = static_cast<uint8_t>(depth);
    (*out)[at + 60] = flags;
}

bool WriteBytes(const fs::path& path, const std::vector<uint8_t>& bytes, std::string* err) {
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

bool WriteText(const fs::path& path, const std::string& text, std::string* err) {
    return WriteBytes(path, std::vector<uint8_t>(text.begin(), text.end()), err);
}

std::string ThreadName(uint32_t thread_id) {
    char b[16];
    snprintf(b, sizeof(b), "%08u", thread_id);
    return std::string(b);
}

fs::path SegmentDir(const fs::path& root, uint32_t thread_id) {
    return root / "threads" / ("thr_" + ThreadName(thread_id)) / "segments" / "seg_00000000";
}

// Only ever wipes a directory this tool produced: an engine carries a
// manifest.json that names a tracedb, and anything else is left alone.
bool IsEngineDir(const fs::path& dir) {
    FILE* f = fopen((dir / "manifest.json").string().c_str(), "rb");
    if (f == nullptr) return false;
    char head[4096] = {0};
    const size_t n = fread(head, 1, sizeof(head) - 1, f);
    fclose(f);
    return std::string(head, n).find("\"threads\"") != std::string::npos;
}

bool PrepareOutputDir(const fs::path& dir, bool force, std::string* err) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) return true;
    if (!fs::is_directory(dir, ec)) {
        *err = "'" + dir.string() + "' exists and is not a directory";
        return false;
    }
    size_t entries = 0;
    for (auto it = fs::directory_iterator(dir, ec); it != fs::directory_iterator();
         it.increment(ec)) {
        entries++;
    }
    if (ec) {
        *err = "cannot read '" + dir.string() + "': " + ec.message();
        return false;
    }
    if (entries == 0 || IsEngineDir(dir)) return true;
    if (!force) {
        *err = "refusing to replace '" + dir.string() +
               "': it holds other files (pass --force to wipe it)";
        return false;
    }
    return true;
}

// Makes `to` resolve to `from` (symlink, or a copy where links are refused).
bool LinkOrCopy(const fs::path& from, const fs::path& to, bool directory, std::string* err) {
    std::error_code ec;
    const fs::path target = fs::absolute(from);
    if (directory) {
        fs::create_directory_symlink(target, to, ec);
    } else {
        fs::create_symlink(target, to, ec);
    }
    if (ec) {
        if (directory) {
            fs::create_directories(to, ec);
            if (!ec) fs::copy(from, to, fs::copy_options::recursive, ec);
        } else {
            fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
        }
    }
    if (ec) {
        *err = "cannot link '" + to.string() + "' to '" + target.string() + "': " + ec.message();
        return false;
    }
    return true;
}

struct ExportStats {
    uint64_t insns = 0;
    uint64_t calls = 0;
    uint64_t flows = 0;
    uint64_t skipped = 0;      // trampoline rows outside the patched prologue
    uint64_t other_module = 0; // rows outside --image (only when given)
    uint64_t nested = 0;
};

struct CalleeStats {
    uint64_t calls = 0;
    uint64_t insns = 0;
    uint32_t depth_min = UINT32_MAX;  // shallowest frame the callee was entered in
    std::set<uint64_t> callers;
};


// A nested frame that is still executing.
struct OpenFrame {
    uint64_t id;
    uint64_t parent;
    uint64_t caller_off;
    uint64_t callee_off;
    uint64_t callsite_off;
    uint64_t enter_id;
    uint32_t depth;
    bool indirect;
    size_t body_first;  // index of the callee's first row
};

void CountCallee(std::map<uint64_t, CalleeStats>* callees, const OpenFrame& f, uint64_t rows) {
    CalleeStats& cs = (*callees)[f.callee_off];
    cs.calls++;
    cs.insns += rows;
    cs.depth_min = std::min(cs.depth_min, f.depth);
    cs.callers.insert(f.caller_off);
}

void CloseFrame(std::vector<OpenFrame>* stack, const ExportOptions& opts,
                std::vector<uint8_t>* rows, std::map<uint64_t, CalleeStats>* callees,
                uint64_t exit_id, bool returned, uint64_t* nested_count) {
    const OpenFrame f = stack->back();
    stack->pop_back();
    const uint8_t flags = static_cast<uint8_t>((f.indirect ? kFlagIndirect : 0u) |
                                               (returned ? 0u : kFlagNoReturn));
    AppendCallRow(rows, f.id, f.parent, opts.image_base + f.caller_off,
                  opts.image_base + f.callee_off, opts.image_base + f.callsite_off,
                  f.enter_id, exit_id, f.depth, flags);
    CountCallee(callees, f, exit_id - f.enter_id - (f.indirect ? 0u : 1u));
    ++*nested_count;
}

bool ExportThread(const ThreadTrace& trace, uint32_t thread_id, const fs::path& root,
                  const fs::path& calls_root, const ExportOptions& opts,
                  std::map<std::string, uint32_t>* mnemonic_ids, ExportStats* stats,
                  std::map<uint64_t, CalleeStats>* callees, std::string* err) {
    const Meta& m = trace.meta;
    const uint64_t base = m.module_base;
    const uint64_t tramp = m.tramp;
    const uint32_t patch = m.patch_insns != 0 ? m.patch_insns : 1;
    if (base == 0) {
        *err = "trace '" + trace.path + "' has no module base";
        return false;
    }

    // Invocations are delimited by End records: the traced function's
    // instructions are contiguous per invocation.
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

    std::vector<uint8_t> trace_bytes, flow_bytes, flat_calls, nested_calls;
    uint64_t next_trace_id = 1;
    uint64_t next_call_id = 1;
    uint64_t next_nested_id = kNestedIdBase;

    for (size_t seg = 0; seg < segments.size(); seg++) {
        struct Mapped {
            uint64_t offset;
            const Insn* insn;
            uint64_t trace_id;
            uint64_t block;  // block record both this row and the next one come from, else 0
            uint64_t seq;    // n of the block record (0: instruction record)
        };
        std::vector<Mapped> mapped;
        mapped.reserve(segments[seg].second - segments[seg].first);
        for (size_t idx = segments[seg].first; idx < segments[seg].second; idx++) {
            const Insn* ins = &trace.insns[idx];
            uint64_t offset = 0;
            if (tramp != 0 && ins->pc >= tramp && ins->pc < tramp + kTrampolineBytes) {
                const uint64_t slot = (ins->pc - tramp) / 4;
                if (slot >= patch) {
                    stats->skipped++;  // generated branch back to the body
                    continue;
                }
                offset = m.target_off + slot * 4;
            } else if (ins->pc >= base) {
                offset = ins->pc - base;
                if (opts.module_end != 0 && offset >= opts.module_end) {
                    // Code from a module listed in trace.modules: it belongs
                    // to another image and has no offset in this one.
                    stats->other_module++;
                    continue;
                }
            } else {
                stats->skipped++;
                continue;
            }
            mapped.push_back({offset, ins, next_trace_id++, ins->block, ins->seq});
        }
        if (mapped.empty()) continue;
        const size_t n = mapped.size();
        const uint64_t exit_id = mapped[n - 1].trace_id + 1;
        ++stats->calls;

        // One row for the invocation itself. bit 0: indirect (calleeTarget is
        // the anchor), bit 3: no return.
        const uint64_t top_id = next_call_id++;
        const uint8_t top_flags =
            static_cast<uint8_t>(kFlagIndirect | (returned[seg] ? 0u : kFlagNoReturn));
        AppendCallRow(&flat_calls, top_id, 0, 0, opts.image_base + m.target_off, 0,
                      mapped[0].trace_id, exit_id, 0, top_flags);

        // Nested frames for calls whose callee executed under instrumentation.
        std::vector<OpenFrame> stack;
        std::vector<uint8_t> nested_rows;
        if (opts.nested_calls) {
            stack.push_back({top_id, 0, m.target_off, m.target_off, 0, mapped[0].trace_id, 0,
                             true, 0});
        }

        for (size_t i = 0; i < n; i++) {
            const Mapped& cur = mapped[i];
            const uint64_t cur_id = cur.trace_id;
            const std::string& mnemonic = trace.mnemonics[cur.insn->mnemonic];

            // A frame ends when control is back at its callsite + 4: at the
            // callee's `ret`, or at the return address itself (a return that
            // is not a `ret`, a PLT stub, an ExecBroker round trip).
            bool ret_used = false;
            while (stack.size() > 1) {
                const OpenFrame& f = stack.back();
                if (!ret_used && (cur.insn->flags & qtrace::trace::kInsnRet) &&
                    i >= f.body_first) {
                    CloseFrame(&stack, opts, &nested_rows, callees, cur_id + 1, true,
                               &stats->nested);
                    ret_used = true;
                } else if (i > f.body_first && cur.offset == f.callsite_off + 4) {
                    CloseFrame(&stack, opts, &nested_rows, callees, cur_id, true,
                               &stats->nested);
                } else {
                    break;
                }
            }

            uint32_t& mid = (*mnemonic_ids)[mnemonic];
            if (mid == 0) mid = static_cast<uint32_t>(mnemonic_ids->size());

            const size_t at = trace_bytes.size();
            trace_bytes.resize(at + 64, 0);
            Put(&trace_bytes, at + 0, cur_id);
            Put(&trace_bytes, at + 8, cur.offset);
            Put(&trace_bytes, at + 16, cur_id);  // timestamp
            trace_bytes[at + 24] = static_cast<uint8_t>(mid);
            trace_bytes[at + 25] = static_cast<uint8_t>(mid >> 8);
            trace_bytes[at + 26] = static_cast<uint8_t>(mid >> 16);
            trace_bytes[at + 27] = static_cast<uint8_t>(mid >> 24);
            Put(&trace_bytes, at + 56, cur_id);  // globalEventId
            ++stats->insns;

            // Rows of one block, or of two blocks the trace recorded back to
            // back (n, n+1), are consecutive instructions. Anything else is a
            // gap where executions were sampled out: no edge crosses it.
            const Mapped& next = mapped[i + 1];
            const bool adjacent = (cur.seq == 0 || next.seq == cur.seq || next.seq == cur.seq + 1);
            if (i + 1 < n && adjacent && !(cur.insn->flags & 0x03)) {  // calls and returns cross the body
                const Mapped& next = mapped[i + 1];
                // xdec rebuilds the CFG from observed successors only, so a
                // conditional branch needs a row even when its not-taken arm is
                // the fall-through (target = pc + 4).
                if (next.offset != cur.offset + 4 || IsBranchMnemonic(mnemonic)) {
                    const size_t fat = flow_bytes.size();
                    flow_bytes.resize(fat + 40, 0);
                    Put(&flow_bytes, fat + 0, cur_id);
                    Put(&flow_bytes, fat + 8, cur_id);
                    Put(&flow_bytes, fat + 16, cur.offset);
                    Put(&flow_bytes, fat + 24, next.offset);
                    flow_bytes[fat + 32] = FlowKindOf(mnemonic);
                    ++stats->flows;
                }
            }

            if (opts.nested_calls && i + 1 < n &&
                (cur.insn->flags & qtrace::trace::kInsnCall) && cur.insn->call_target != 0 &&
                mapped[i + 1].insn->pc == cur.insn->call_target) {
                const bool indirect = mnemonic.rfind("blr", 0) == 0;
                const OpenFrame& parent = stack.back();
                // `bl` frames start at the callsite row (xdec then skips it);
                // `blr` frames start at the callee's first row.
                stack.push_back({next_nested_id++, parent.id, parent.callee_off,
                                 mapped[i + 1].offset, cur.offset,
                                 indirect ? mapped[i + 1].trace_id : cur_id,
                                 static_cast<uint32_t>(stack.size()), indirect, i + 1});
            }
        }
        // Frames still open when the recording stopped never returned.
        while (stack.size() > 1) {
            CloseFrame(&stack, opts, &nested_rows, callees, exit_id, false, &stats->nested);
        }
        if (!nested_rows.empty()) {
            // Frames close out of order; keep the file ordered by entry.
            std::vector<size_t> offsets;
            for (size_t at = 0; at < nested_rows.size(); at += 64) offsets.push_back(at);
            std::sort(offsets.begin(), offsets.end(), [&](size_t a, size_t b) {
                const uint64_t ea = Rd64(&nested_rows[a + 40]);
                const uint64_t eb = Rd64(&nested_rows[b + 40]);
                if (ea != eb) return ea < eb;
                return Rd64(&nested_rows[a]) < Rd64(&nested_rows[b]);
            });
            for (size_t at : offsets) {
                nested_calls.insert(nested_calls.end(), nested_rows.begin() + at,
                                    nested_rows.begin() + at + 64);
            }
        }
    }

    if (trace_bytes.empty()) {
        *err = "trace '" + trace.path + "' contains no instructions";
        return false;
    }
    std::error_code ec;
    const fs::path seg = SegmentDir(root, thread_id);
    fs::create_directories(seg, ec);
    if (ec) {
        *err = "cannot create '" + seg.string() + "': " + ec.message();
        return false;
    }
    if (!WriteBytes(seg / "trace.row", trace_bytes, err) ||
        !WriteBytes(seg / "callgraph.row", flat_calls, err) ||
        !WriteBytes(seg / "flow.row", flow_bytes, err)) {
        return false;
    }
    if (!calls_root.empty()) {
        // The nested engine differs only in its callgraph; the row streams
        // are linked from the flat one so a large trace is not stored twice.
        const fs::path cseg = SegmentDir(calls_root, thread_id);
        fs::create_directories(cseg, ec);
        if (ec) {
            *err = "cannot create '" + cseg.string() + "': " + ec.message();
            return false;
        }
        std::vector<uint8_t> all = flat_calls;
        all.insert(all.end(), nested_calls.begin(), nested_calls.end());
        if (!LinkOrCopy(seg / "trace.row", cseg / "trace.row", false, err) ||
            !LinkOrCopy(seg / "flow.row", cseg / "flow.row", false, err) ||
            !WriteBytes(cseg / "callgraph.row", all, err)) {
            return false;
        }
    }

    stats->insns = trace_bytes.size() / 64;
    stats->flows = flow_bytes.size() / 40;
    return true;
}

void AppendManifestThread(std::string* manifest, uint32_t thread_id, uint64_t insns,
                          uint64_t calls, uint64_t flows) {
    if (manifest->back() != '[') *manifest += ",";
    char seg[256];
    snprintf(seg, sizeof(seg),
             "{\"thread_id\":%u,\"segments\":[{\"id\":0,\"min_trace_id\":1,"
             "\"max_trace_id\":%llu,\"n_trace\":%llu,\"n_callgraph\":%llu,"
             "\"n_flow\":%llu}]}",
             thread_id, static_cast<unsigned long long>(insns),
             static_cast<unsigned long long>(insns),
             static_cast<unsigned long long>(calls),
             static_cast<unsigned long long>(flows));
    *manifest += seg;
}

bool WriteManifest(const fs::path& root, std::string manifest, std::string* err) {
    return WriteText(root / "manifest.json", manifest + "]}", err);
}

// mnemonic.dict: u32 magic, u32 version, u32 count, then u32 len + bytes.
bool WriteMnemonicDict(const fs::path& root,
                       const std::map<std::string, uint32_t>& mnemonic_ids, std::string* err) {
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
    std::error_code ec;
    fs::create_directories(root / "dicts", ec);
    return WriteBytes(root / "dicts" / "mnemonic.dict", dict, err);
}

// Most-executed callee first.
std::vector<std::pair<uint64_t, CalleeStats>> SortCallees(
    const std::map<uint64_t, CalleeStats>& callees) {
    std::vector<std::pair<uint64_t, CalleeStats>> ordered(callees.begin(), callees.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        if (a.second.insns != b.second.insns) return a.second.insns > b.second.insns;
        return a.first < b.first;
    });
    return ordered;
}

// callees.json: the nested-call totals a decompiler run can iterate.
std::string CalleeJson(const std::vector<std::pair<uint64_t, CalleeStats>>& callees) {
    std::string out = "{\"callees\":[";
    bool first = true;
    for (const auto& [off, cs] : callees) {
        if (!first) out += ",";
        first = false;
        char head[128];
        snprintf(head, sizeof(head),
                 "{\"offset\":%llu,\"calls\":%llu,\"insns\":%llu,\"depth\":%u,\"callers\":[",
                 static_cast<unsigned long long>(off),
                 static_cast<unsigned long long>(cs.calls),
                 static_cast<unsigned long long>(cs.insns), cs.depth_min);
        out += head;
        bool first_caller = true;
        for (uint64_t caller : cs.callers) {
            if (!first_caller) out += ",";
            first_caller = false;
            snprintf(head, sizeof(head), "%llu", static_cast<unsigned long long>(caller));
            out += head;
        }
        out += "]}";
    }
    return out + "]}";
}

}  // namespace

// qtrace export <trace.bin>... -o <engine-dir> [--image lib.so] [--image-base 0x...]
//                  [--calls] [--force] [--strict] [--sample-blocks N]
//
// A block-granularity trace (qtrace --set trace.granularity=block) holds one
// record per basic block; --image is then required, the rows of a block are
// read from the module. --sample-blocks N expands each block in full for its
// first N executions only; the later ones are left out, and no CFG edge is
// written across the gaps they leave.
int CommandExportDb(int argc, char** argv) {
    std::vector<std::string> inputs;
    std::string out_dir, image, err;
    uint64_t image_base = 0;
    uint32_t sample_blocks = 0;
    bool calls = false, force = false, strict = false;
    for (int i = 2; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "-o" || a == "--out" || a == "--image-base" || a == "--image" ||
            a == "--sample-blocks") {
            if (i + 1 >= argc) {
                fprintf(stderr, "export: %s needs a value\n", a.c_str());
                return 2;
            }
            if (a == "--image-base") image_base = strtoull(argv[++i], nullptr, 0);
            else if (a == "--image") image = argv[++i];
            else if (a == "--sample-blocks") sample_blocks = strtoul(argv[++i], nullptr, 0);
            else out_dir = argv[++i];
        } else if (a == "--calls") {
            calls = true;
        } else if (a == "--force") {
            force = true;
        } else if (a == "--strict") {
            strict = true;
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
                "[--image lib.so] [--image-base 0x...] [--calls] [--force] [--strict]\n");
        return 2;
    }

    ExportOptions opts;
    opts.image_base = image_base;
    opts.nested_calls = calls;
    opts.sample_blocks = sample_blocks;
    ImageBytes image_bytes;
    if (!image.empty() && image_bytes.Load(image.c_str())) {
        opts.image = &image_bytes;
    }
    const fs::path calls_dir(out_dir + ".calls");
    if (!PrepareOutputDir(out_dir, force, &err) ||
        (calls && !PrepareOutputDir(calls_dir, force, &err))) {
        fprintf(stderr, "export: %s\n", err.c_str());
        return 2;
    }
    if (!image.empty()) {
        opts.module_end = ElfImageEnd(image.c_str());
        if (opts.module_end == 0) {
            fprintf(stderr,
                    "export: warning: %s is not an ELF64 image; rows from other modules "
                    "cannot be told apart and are kept\n",
                    image.c_str());
        }
    }

    std::error_code ec;
    fs::remove_all(out_dir, ec);
    fs::create_directories(fs::path(out_dir) / "dicts", ec);
    if (calls) {
        fs::remove_all(calls_dir, ec);
        fs::create_directories(calls_dir, ec);
    }

    std::map<std::string, uint32_t> mnemonic_ids{{"?", 0}};
    std::map<uint64_t, CalleeStats> callees;
    std::set<uint32_t> used_threads;
    std::string manifest = "{\"version\":6,\"threads\":[";
    std::string calls_manifest = "{\"version\":6,\"threads\":[";
    uint32_t next_thread = 1;
    uint64_t total_insns = 0, total_flows = 0, total_calls = 0, total_skipped = 0,
             total_other = 0, total_nested = 0;
    size_t threads = 0;
    int failed = 0, damaged = 0;

    for (const std::string& input : inputs) {
        ThreadTrace trace;
        err.clear();
        if (!ReadTrace(input, &trace, &err, &opts)) {
            fprintf(stderr, "export: %s\n", err.c_str());
            failed++;
            continue;
        }
        if (trace.damaged_at >= 0) {
            damaged++;
            fprintf(stderr,
                    "export: %s: '%s' stops decoding at byte %ld (%s); the %zu instruction "
                    "rows before it are exported, the rest is lost\n",
                    strict ? "error" : "warning", input.c_str(), trace.damaged_at,
                    trace.unknown_kind >= 0
                        ? "unknown record kind"
                        : "partial record: the process died or the file was pulled mid-flush",
                    trace.insns.size());
            if (strict) continue;
        }
        uint32_t thread_id = trace.meta.tid;
        if (thread_id == 0 || used_threads.count(thread_id) != 0) {
            while (used_threads.count(next_thread) != 0) next_thread++;
            thread_id = next_thread++;
        }
        used_threads.insert(thread_id);

        ExportStats st;
        if (!ExportThread(trace, thread_id, out_dir, calls ? calls_dir.string() : "", opts,
                          &mnemonic_ids, &st, &callees, &err)) {
            fprintf(stderr, "export: %s\n", err.c_str());
            failed++;
            continue;
        }
        threads++;
        total_insns += st.insns;
        total_calls += st.calls;
        total_flows += st.flows;
        total_skipped += st.skipped;
        total_other += st.other_module;
        total_nested += st.nested;

        AppendManifestThread(&manifest, thread_id, st.insns, st.calls, st.flows);
        if (calls) {
            AppendManifestThread(&calls_manifest, thread_id, st.insns, st.calls + st.nested,
                                 st.flows);
        }
        fprintf(stderr,
                "export: %s -> thread %u: %llu insns, %llu invocations, %llu flow rows "
                "(%llu trampoline rows skipped)\n",
                input.c_str(), thread_id, static_cast<unsigned long long>(st.insns),
                static_cast<unsigned long long>(st.calls),
                static_cast<unsigned long long>(st.flows),
                static_cast<unsigned long long>(st.skipped));
    }
    if (failed != 0) {
        fprintf(stderr, "export: %d input(s) failed\n", failed);
        return 1;
    }
    if (damaged != 0 && strict) {
        fprintf(stderr, "export: %d damaged input(s) rejected (--strict)\n", damaged);
        return 1;
    }

    if (!WriteManifest(out_dir, manifest, &err) ||
        !WriteMnemonicDict(out_dir, mnemonic_ids, &err)) {
        fprintf(stderr, "export: %s\n", err.c_str());
        return 1;
    }
    const std::vector<std::pair<uint64_t, CalleeStats>> ordered = SortCallees(callees);
    if (calls) {
        // The dictionary is shared with the flat engine; the manifest and the
        // callgraph rows are the nested engine's own.
        if (!WriteManifest(calls_dir, calls_manifest, &err) ||
            !LinkOrCopy(fs::path(out_dir) / "dicts", calls_dir / "dicts", true, &err) ||
            !WriteText(calls_dir / "callees.json", CalleeJson(ordered), &err)) {
            fprintf(stderr, "export: %s\n", err.c_str());
            return 1;
        }
    }

    fprintf(stderr,
            "export: wrote %s (threads=%zu, insns=%llu, invocations=%llu, flows=%llu, "
            "skipped=%llu)\n",
            out_dir.c_str(), threads, static_cast<unsigned long long>(total_insns),
            static_cast<unsigned long long>(total_calls),
            static_cast<unsigned long long>(total_flows),
            static_cast<unsigned long long>(total_skipped));
    if (total_other != 0) {
        fprintf(stderr, "export: %llu row(s) executed in other modules were left out\n",
                static_cast<unsigned long long>(total_other));
    }
    if (calls) {
        fprintf(stderr,
                "export: wrote %s (nested callgraph: %llu frames) -- decompile a callee "
                "with: xdec decompile <image> <offset> --engine %s\n",
                calls_dir.string().c_str(), static_cast<unsigned long long>(total_nested),
                calls_dir.string().c_str());
        fprintf(stderr, "export: in-module callees (offset, calls, executed rows, share of "
                        "trace, callers):\n");
        int shown = 0;
        for (const auto& [off, cs] : ordered) {
            if (shown++ == 12) {
                fprintf(stderr, "export:   ... %zu more in %s\n", ordered.size() - 12,
                        (calls_dir / "callees.json").string().c_str());
                break;
            }
            std::string callers;
            for (uint64_t caller : cs.callers) {
                char c[32];
                snprintf(c, sizeof(c), "%s0x%llx", callers.empty() ? "" : ",",
                         static_cast<unsigned long long>(caller));
                callers += c;
            }
            fprintf(stderr, "export:   0x%-8llx %6llu %12llu %6.1f%%  %s\n",
                    static_cast<unsigned long long>(off),
                    static_cast<unsigned long long>(cs.calls),
                    static_cast<unsigned long long>(cs.insns),
                    total_insns != 0 ? 100.0 * static_cast<double>(cs.insns) /
                                           static_cast<double>(total_insns)
                                     : 0.0,
                    callers.c_str());
        }
    }
    return 0;
}
