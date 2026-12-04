#include "callbacks.h"

#include <cstdio>
#include <cstring>

#include "arm64_constants.h"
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
    s->sym->Format(pc, out, cap);
}

}  // namespace

QBDI::VMAction PreInstCb(QBDI::VM*, QBDI::GPRState* gpr, QBDI::FPRState*, void* data) {
    Session* s = static_cast<Session*>(data);
    if (s->stopped) return QBDI::CONTINUE;
    if (TraceBudgetExhausted()) {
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

    const QBDI::InstAnalysis* a = vm->getInstAnalysis(
        QBDI::ANALYSIS_INSTRUCTION | QBDI::ANALYSIS_DISASSEMBLY | QBDI::ANALYSIS_SYMBOL);
    if (a == nullptr) return QBDI::CONTINUE;

    char sym[160];
    if (a->symbolName != nullptr && a->symbolName[0] != 0) {
        std::snprintf(sym, sizeof(sym), "%s+0x%x", a->symbolName, a->symbolOffset);
    } else {
        FormatSym(s, a->address, sym, sizeof(sym));
    }

    RegChange chg[40];
    size_t nchg = 0;
    if (s->cfg->regs != RegsMode::None) {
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

    const char* asm_text = a->disassembly != nullptr ? a->disassembly : "?";
    s->writer->Insn(s->cur, a->address, sym, asm_text, chg, nchg, a->isCall, a->isReturn);

    if (a->isCall) {
        const uint64_t target = CallTarget(a->address, s->pre);
        char tsym[160];
        if (target != 0) {
            FormatSym(s, target, tsym, sizeof(tsym));
        } else {
            std::snprintf(tsym, sizeof(tsym), "?");
        }
        CallArg args[8];
        for (int i = 0; i < 8; i++) {
            args[i].value = QBDI_GPR_GET(&s->pre, i);
            if (s->cfg->strings) {
                args[i].has_text = DescribeValue(args[i].value, args[i].text, sizeof(args[i].text));
            }
        }
        s->writer->Call(s->cur, a->address, target, tsym, args, 8);
    }

    if (a->isReturn) {
        const uint64_t x0 = QBDI_GPR_GET(gpr, 0);
        const uint64_t q0[2] = {static_cast<uint64_t>(fpr->v0), static_cast<uint64_t>(fpr->v0 >> 64)};
        char text[80] = {0};
        bool has_text = false;
        if (s->cfg->strings) has_text = DescribeValue(x0, text, sizeof(text));
        s->writer->Ret(s->cur, a->address, x0, s->cfg->fp, q0,
                       has_text ? text : nullptr);
    }
    return QBDI::CONTINUE;
}

QBDI::VMAction MemAccessCb(QBDI::VM* vm, QBDI::GPRState*, QBDI::FPRState*, void* data) {
    Session* s = static_cast<Session*>(data);
    if (s->stopped) return QBDI::CONTINUE;
    const MemMode mode = s->cfg->mem;
    if (mode == MemMode::None) return QBDI::CONTINUE;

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
        s->writer->Mem(s->cur, rec);
    }
    return QBDI::CONTINUE;
}

}  // namespace qtrace
