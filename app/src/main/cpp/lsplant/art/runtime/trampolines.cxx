module;

#include <dlfcn.h>
#include <link.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "logging.hpp"

export module lsplant:trampolines;

namespace {

// BL imm26
constexpr uint32_t kBlMask = 0xFC000000;
constexpr uint32_t kBl = 0x94000000;
// SUB (immediate, 64-bit, shift 0) Sp, Sp, #imm12
constexpr uint32_t kSubSpMask = 0xFFC003FF;
constexpr uint32_t kSubSp = 0xD10003FF;
constexpr size_t kMaxPrologueInstructions = 64;

struct Scan {
    uintptr_t helper;
    std::vector<const uint32_t *> calls;
};

int OnPhdr(dl_phdr_info *info, size_t, void *data) {
    auto *scan = static_cast<Scan *>(data);
    if (!info->dlpi_name || !strstr(info->dlpi_name, "libart.so")) return 0;

    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) &phdr = info->dlpi_phdr[i];
        if (phdr.p_type != PT_LOAD || !(phdr.p_flags & PF_X)) continue;

        const uintptr_t begin = info->dlpi_addr + phdr.p_vaddr;
        const uintptr_t end = begin + phdr.p_memsz;
        for (uintptr_t pc = begin; pc + 4 <= end; pc += 4) {
            const uint32_t inst = *reinterpret_cast<const uint32_t *>(pc);
            if ((inst & kBlMask) != kBl) continue;
            const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(inst << 6) >> 4);
            if (static_cast<uintptr_t>(static_cast<int64_t>(pc) + offset) == scan->helper) {
                scan->calls.push_back(reinterpret_cast<const uint32_t *>(pc));
            }
        }
    }
    return 1;
}

}  // namespace

export namespace lsplant::art {

// Address of the assembly trampoline that is the only caller of `helper`.
//
// User builds strip libart.so down to .dynsym, which exports the C helpers
// (artQuickGenericJniTrampoline, artQuickToInterpreterBridge, ...) but not the
// assembly entry points that call them. Each entry point is however the single
// caller of its helper and starts with `sub sp, sp, #imm`, which is enough to
// find it: scan libart's executable segments for the one BL targeting the
// helper, then walk back to that stack adjustment.
const uint32_t *FindTrampolineCalling(const void *helper) {
    if (!helper) return nullptr;

    Scan scan{reinterpret_cast<uintptr_t>(helper), {}};
    dl_iterate_phdr(OnPhdr, &scan);
    if (scan.calls.size() != 1) {
        LOGW("Expected exactly one caller of %p in libart.so, found %zu", helper,
             scan.calls.size());
        return nullptr;
    }

    const uint32_t *call = scan.calls[0];
    for (size_t back = 1; back <= kMaxPrologueInstructions; back++) {
        const uint32_t *pc = call - back;
        if ((*pc & kSubSpMask) == kSubSp) {
            LOGD("Trampoline calling %p starts at %p", helper, pc);
            return pc;
        }
    }
    LOGW("No stack adjustment found before the call to %p", helper);
    return nullptr;
}

}  // namespace lsplant::art
