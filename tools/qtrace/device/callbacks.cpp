#include "callbacks.h"

#include <cstdio>
#include <cstring>

#include "arm64_constants.h"
#include "trace_format.h"
#include "values.h"
#include "session.h"

namespace qtrace {

void Session::Stop(const char* why) {
    stopped = true;
    std::snprintf(stop_reason, sizeof(stop_reason), "%s", why);
}

namespace {

constexpr uint32_t kBlrEncoding = 0xD63F0000;

bool IsBlrInst(uint32_t inst) { return (inst & 0xFFFFFC1Fu) == kBlrEncoding; }

// Absolute call target of the instruction at `pc`, using the pre-instruction
// state for register-indirect calls.
uint64_t CallTarget(uint64_t pc, const QBDI::GPRState& pre) {
    uint32_t inst = 0;
    if (!IsReadable(pc, sizeof(inst))) return 0;
    std::memcpy(&inst, reinterpret_cast<const void*>(pc), sizeof(inst));
    if (arm64::IsBl(inst)) {
        return static_cast<uint64_t>(static_cast<int64_t>(pc) + arm64::DecodeImm26(inst));
    }
    if (IsBlrInst(inst)) {
        const int rn = static_cast<int>((inst >> 5) & 31);
        return QBDI_GPR_GET(&pre, rn);
    }
    return 0;
}

void FormatSym(const Session* s, uint64_t pc, char* out, size_t cap) {
    const TargetDesc* d = s->desc;
    if (d != nullptr && pc >= d->tramp && pc < d->tramp + kTrampolineBytes) {
        std::snprintf(out, cap, "orig(%s)+0x%llx", d->symbol,
                      static_cast<unsigned long long>(pc - d->tramp));
        return;
    }
    // Default: module + offset only (cheap). trace.symbols = on adds the
    // symbol name, which needs the module's ELF symbol table.
    if (s->cfg->symbols) {
        s->sym->Format(pc, out, cap);
    } else {
        s->sym->FormatModule(pc, out, cap);
    }
}

}  // namespace

QBDI::VMAction PreInstCb(QBDI::VM*, QBDI::GPRState* gpr, QBDI::FPRState*, void* data) {
    Session* s = static_cast<Session*>(data);
    if (s->stopped) return QBDI::CONTINUE;
    if (s->writer->BudgetFull()) {
        s->Stop("budget");
        return QBDI::CONTINUE;
    }
    if (s->insns >= s->cfg->max_insns) {
        s->Stop("insn-limit");
        return QBDI::CONTINUE;
    }
    s->insns++;
    s->cur = s->insns;
    s->pre = *gpr;
    s->have_pre = true;
    return QBDI::CONTINUE;
}

QBDI::VMAction PostInstCb(QBDI::VM* vm, QBDI::GPRState* gpr, QBDI::FPRState* fpr, void* data) {
    Session* s = static_cast<Session*>(data);
    if (s->stopped || !s->have_pre) return QBDI::CONTINUE;
    s->have_pre = false;

    const bool bin = s->cfg->format == OutFormat::Bin;
    const bool want_insn = !s->cfg->calls_only;
    // PREINST convention: the state's pc is the address of the instruction
    // that just ran. A hit in the pc memo costs one probe and no analysis,
    // no symbol formatting and no string hashing.
    uint64_t pc = s->pre.pc;
    uint8_t flags = 0;
    uint32_t sym_id = 0;
    uint32_t asm_id = 0;
    char sym_buf[160] = {0};
    const char* sym_text = "";
    const char* asm_text = "";
    bool have = false;

    if (bin) {
        if (!s->insn_memo) s->insn_memo.reset(new InsnMemo[kInsnMemoSize]());
        InsnMemo& m = s->insn_memo[(pc * 0x9E3779B97F4A7C15ull) >> (64 - kInsnMemoBits)];
        if (m.valid && m.pc == pc) {
            flags = m.flags;
            sym_id = m.sym_id;
            asm_id = m.asm_id;
            have = true;
        }
    }
    if (!have) {
        uint32_t atype = QBDI::ANALYSIS_INSTRUCTION;
        if (want_insn && s->cfg->asm_text) atype |= QBDI::ANALYSIS_DISASSEMBLY;
        const QBDI::InstAnalysis* a =
            vm->getInstAnalysis(static_cast<QBDI::AnalysisType>(atype));
        if (a == nullptr) return QBDI::CONTINUE;
        if (a->isCall) flags |= trace::kInsnCall;
        if (a->isReturn) flags |= trace::kInsnRet;
        if (s->cfg->syscalls && a->mnemonic != nullptr &&
            std::strncmp(a->mnemonic, "svc", 3) == 0) {
            flags |= trace::kInsnSyscall;
        }
        pc = a->address;
        if (want_insn) {
            FormatSym(s, pc, sym_buf, sizeof(sym_buf));
            sym_text = sym_buf;
            if (bin) sym_id = s->writer->InternText(sym_buf);
            if (s->cfg->asm_text && a->disassembly != nullptr) {
                asm_text = a->disassembly;
                if (bin) asm_id = s->writer->InternText(asm_text);
            }
        }
        if (bin) {
            InsnMemo& m = s->insn_memo[(pc * 0x9E3779B97F4A7C15ull) >> (64 - kInsnMemoBits)];
            m.pc = pc;
            m.sym_id = sym_id;
            m.asm_id = asm_id;
            m.flags = flags;
            m.valid = 1;
        }
    }

    RegChange chg[40];
    size_t nchg = 0;
    if (want_insn && s->cfg->regs != RegsMode::None) {
        for (int i = 0; i <= 32 && nchg < sizeof(chg) / sizeof(chg[0]); i++) {
            const uint64_t before = QBDI_GPR_GET(&s->pre, i);
            const uint64_t after = QBDI_GPR_GET(gpr, i);
            if (s->cfg->regs == RegsMode::All || before != after) {
                chg[nchg].reg = i;
                chg[nchg].before = before;
                chg[nchg].after = after;
                nchg++;
            }
        }
    }

    if (!want_insn) {
        // CALL/RET (and syscall) rows below are the only output wanted.
    } else if (bin) {
        s->writer->InsnCached(s->cur, pc, sym_id, asm_id, chg, nchg, flags);
    } else {
        s->writer->Insn(s->cur, pc, sym_text, asm_text, chg, nchg,
                        (flags & trace::kInsnCall) != 0,
                        (flags & trace::kInsnRet) != 0);
    }

    if (flags & trace::kInsnCall && s->cfg->calls) {
        const uint64_t target = CallTarget(pc, s->pre);
        char tsym[160] = {0};
        if (target != 0) {
            FormatSym(s, target, tsym, sizeof(tsym));
        } else {
            std::snprintf(tsym, sizeof(tsym), "?");
        }
        CallArg args[8];
        for (int i = 0; i < 8; i++) {
            args[i].value = QBDI_GPR_GET(&s->pre, i);
            args[i].has_text = false;
            if (s->cfg->strings) {
                args[i].has_text = DescribeValue(args[i].value, args[i].text,
                                                 sizeof(args[i].text));
            }
        }
        s->writer->Call(s->cur, pc, target, tsym, args, 8);
    }

    if (flags & trace::kInsnRet && s->cfg->calls) {
        const uint64_t x0 = QBDI_GPR_GET(gpr, 0);
        const uint64_t q0[2] = {static_cast<uint64_t>(fpr->v0),
                                static_cast<uint64_t>(fpr->v0 >> 64)};
        char text[80] = {0};
        bool has_text = false;
        if (s->cfg->strings) has_text = DescribeValue(x0, text, sizeof(text));
        s->writer->Ret(s->cur, pc, x0, s->cfg->fp, q0,
                       has_text ? text : nullptr);
    }
    if ((flags & trace::kInsnSyscall) && s->cfg->syscalls) {
        CallArg args[8];
        for (int i = 0; i < 8; i++) {
            args[i].value = QBDI_GPR_GET(&s->pre, i);
            args[i].has_text = false;
            if (s->cfg->strings) {
                args[i].has_text = DescribeValue(args[i].value, args[i].text,
                                                 sizeof(args[i].text));
            }
        }
        char sym[] = "svc";
        s->writer->Call(s->cur, pc, 0, sym, args, 8);
    }

    return QBDI::CONTINUE;
}

QBDI::VMAction BlockEntryCb(QBDI::VM*, const QBDI::VMState* state, QBDI::GPRState* gpr,
                            QBDI::FPRState*, void* data) {
    Session* s = static_cast<Session*>(data);
    // Until this block gets its record, its memory accesses belong to no row.
    s->block_recording = false;
    if (s->stopped) return QBDI::CONTINUE;
    if (s->writer->BudgetFull()) {
        s->Stop("budget");
        return QBDI::CONTINUE;
    }
    const uint64_t start = state->basicBlockStart;
    const uint64_t end = state->basicBlockEnd;
    s->insns += end > start ? (end - start) / 4 : 0;
    if (s->insns >= s->cfg->max_insns) {
        s->Stop("insn-limit");
        return QBDI::CONTINUE;
    }
    // `n` counts every block entry, recorded or sampled out, so the reader
    // can tell adjacent blocks (n, n+1) from a gap.
    s->blocks++;
    s->cur = s->blocks;
    if (s->cfg->repeat != 0) {
        const uint32_t seen = ++s->block_seen[start];
        if (seen > s->cfg->repeat &&
            (s->always_abs == nullptr || s->always_abs->find(start) == s->always_abs->end())) {
            return QBDI::CONTINUE;
        }
    }

    // What changed since the previous block was entered: the net effect of
    // the block that just ran, seen at the entry of this one.
    RegChange chg[40];
    size_t nchg = 0;
    if (s->cfg->regs != RegsMode::None) {
        for (int i = 0; i <= 32 && nchg < sizeof(chg) / sizeof(chg[0]); i++) {
            const uint64_t before = s->have_block_prev ? QBDI_GPR_GET(&s->block_prev, i)
                                                       : QBDI_GPR_GET(gpr, i);
            const uint64_t after = QBDI_GPR_GET(gpr, i);
            if (s->cfg->regs == RegsMode::All || before != after) {
                chg[nchg].reg = i;
                chg[nchg].before = before;
                chg[nchg].after = after;
                nchg++;
            }
        }
    }
    s->writer->Block(s->cur, start, end, chg, nchg);
    s->block_recording = true;
    s->block_prev = *gpr;
    s->have_block_prev = true;
    return QBDI::CONTINUE;
}

QBDI::VMAction MemAccessCb(QBDI::VM* vm, QBDI::GPRState*, QBDI::FPRState*, void* data) {
    Session* s = static_cast<Session*>(data);
    if (s->stopped) return QBDI::CONTINUE;
    const MemMode mode = s->cfg->mem;
    if (mode == MemMode::None) return QBDI::CONTINUE;
    // Block granularity: only accesses made by a block that produced a BLOCK
    // record are kept (the record itself names the block, no per-access `n`).
    const bool block = s->cfg->granularity == Granularity::Block;
    if (block && !s->block_recording) return QBDI::CONTINUE;

    for (const QBDI::MemoryAccess& m : vm->getInstMemoryAccess()) {
        if (s->mems >= s->cfg->max_mem) {
            s->Stop("mem-limit");
            break;
        }
        const bool write = (m.type & QBDI::MEMORY_WRITE) != 0;
        if (mode == MemMode::Write && !write) continue;
        if (mode == MemMode::Read && write) continue;

        MemAccRec rec;
        rec.write = write;
        rec.addr = m.accessAddress;
        rec.size = m.size;
        rec.value = m.value;
        rec.has_value = m.size <= sizeof(uint64_t);
        if (s->cfg->strings) {
            rec.has_text = DescribeValue(m.value, rec.text, sizeof(rec.text));
        }
        s->mems++;
        if (block) {
            s->writer->MemPc(static_cast<uint64_t>(m.instAddress), rec);
        } else {
            s->writer->Mem(s->cur, rec);
        }
    }
    return QBDI::CONTINUE;
}

}  // namespace qtrace
