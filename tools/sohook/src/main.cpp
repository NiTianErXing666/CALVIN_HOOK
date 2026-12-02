#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <unistd.h>

#include "arm64_constants.h"
#include "arm64_emit.h"
#include "elf_image.h"
#include "handler_build.h"
#include "payload.h"
#include "relocator_static.h"

namespace {

using sohook::ElfFile;
using sohook::HookLayout;
using sohook::HookMode;
using sohook::HookSpec;
using sohook::Payload;
using sohook::StaticReloc;

namespace fs = std::filesystem;

constexpr uint64_t kMagic = 0x31304B4F4F484F53ull;  // "SOHOOK01"
constexpr size_t kRegistryHeader = 24;
constexpr size_t kRegistryEntry = 88;

// Per-hook options. `--symbol`/`--vaddr` start a new hook; the mode options
// that follow apply to it until the next `--symbol`/`--vaddr`.
struct HookOpt {
    std::string symbol;
    uint64_t vaddr = 0;
    bool have_vaddr = false;
    std::string name;
    bool have_name = false;

    std::string handler_symbol;
    std::string source;
    std::vector<std::string> includes;
    std::vector<std::string> cflags;

    std::string return_value;
    bool have_return = false;
    bool passthrough = false;
    int force_tier = 0;
};

struct Options {
    std::string input;
    std::string output;
    bool dry_run = false;
    bool verbose = false;
    std::string ndk;
    std::vector<HookOpt> hooks;
};

[[noreturn]] void Die(const std::string &msg) {
    fprintf(stderr, "sohook: %s\n", msg.c_str());
    exit(1);
}

uint64_t AlignUp(uint64_t v, uint64_t a) {
    return (v + a - 1) / a * a;
}

uint64_t ParseUint(const std::string &s, bool *ok) {
    *ok = false;
    if (s.empty()) return 0;
    errno = 0;
    char *end = nullptr;
    uint64_t v = strtoull(s.c_str(), &end, 0);
    if (errno != 0 || end == s.c_str() || *end != '\0') return 0;
    *ok = true;
    return v;
}

bool ParseReturn(const std::string &s, HookSpec *spec) {
    if (s == "void" || s == "-") {
        spec->return_void = true;
        return true;
    }
    errno = 0;
    char *end = nullptr;
    long long v = strtoll(s.c_str(), &end, 0);
    if (errno != 0 || end == s.c_str() || *end != '\0') return false;
    spec->return_void = false;
    spec->return_value = static_cast<uint64_t>(v);
    return true;
}

bool IsIdentChar(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

uint64_t MaxLoadAlign(const ElfFile &elf) {
    uint64_t align = 0x1000;
    for (const Elf64_Phdr &ph : elf.phdrs) {
        if (ph.p_type != PT_LOAD) continue;
        if (ph.p_align > align) align = ph.p_align;
    }
    return align;
}

uint64_t MaxLoadEnd(const ElfFile &elf) {
    uint64_t end = 0;
    for (const Elf64_Phdr &ph : elf.phdrs) {
        if (ph.p_type != PT_LOAD) continue;
        uint64_t e = ph.p_vaddr + ph.p_memsz;
        if (e > end) end = e;
    }
    return end;
}

// --- target checks ---------------------------------------------------------

bool IsExecVaddr(const ElfFile &elf, uint64_t vaddr) {
    for (const Elf64_Phdr &ph : elf.phdrs) {
        if (ph.p_type != PT_LOAD) continue;
        if (!(ph.p_flags & PF_X)) continue;
        if (vaddr >= ph.p_vaddr && vaddr < ph.p_vaddr + ph.p_filesz) return true;
    }
    return false;
}

bool ReadInsns(const ElfFile &elf, uint64_t vaddr, uint32_t *out, uint32_t count) {
    return elf.ReadVaddr(vaddr, out, static_cast<size_t>(count) * 4);
}

bool IsEarlyExit(uint32_t inst) {
    return sohook::a64::IsBr(inst) || sohook::a64::IsBlr(inst) || sohook::a64::IsRet(inst);
}

// A branch or PC-relative reference from outside the relocated range must not
// land inside the bytes the patch overwrites.
bool HasIncomingRef(const ElfFile &elf, uint64_t start, uint64_t end) {
    using namespace arm64;
    for (const Elf64_Phdr &ph : elf.phdrs) {
        if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X)) continue;
        const uint64_t first = ph.p_offset;
        const uint64_t last = ph.p_offset + ph.p_filesz;
        for (uint64_t off = AlignUp(first, 4); off + 4 <= last; off += 4) {
            uint32_t inst = 0;
            if (!elf.ReadAt(off, &inst, 4)) return false;
            uint64_t vaddr = 0;
            if (!elf.OffsetToVaddr(off, &vaddr)) continue;
            int64_t target = -1;
            if (IsB(inst) || IsBl(inst)) {
                target = static_cast<int64_t>(vaddr) + DecodeImm26(inst);
            } else if (IsBCond(inst) || IsCBZ(inst) || IsCBNZ(inst)) {
                target = static_cast<int64_t>(vaddr) + DecodeImm19(inst);
            } else if (IsTBZ(inst) || IsTBNZ(inst)) {
                target = static_cast<int64_t>(vaddr) + DecodeImm14(inst);
            } else if (IsADR(inst)) {
                target = static_cast<int64_t>(vaddr) + DecodeAdrImm(inst);
            } else if (IsADRP(inst)) {
                target = static_cast<int64_t>(vaddr) + DecodeAdrpImm(inst);
            } else if (IsLdrLiteral(inst)) {
                target = static_cast<int64_t>(vaddr) + DecodeImm19(inst);
            }
            if (target >= 0 && static_cast<uint64_t>(target) >= start &&
                static_cast<uint64_t>(target) < end) {
                return true;
            }
        }
    }
    return false;
}

// Highest file offset (exclusive) up to which a relay may be placed in this
// executable segment. Normally its p_filesz end; but the zero padding after
// it, up to the end of its last 4K page, is also mapped executable (bionic
// maps whole pages and only zero-fills tails of writable segments), so it
// counts too when no other LOAD shares that page, the file really contains
// the bytes, and no section or table lives there.
uint64_t CaveFileLimit(const ElfFile &elf, const Elf64_Phdr &ph) {
    const uint64_t file_end = ph.p_offset + ph.p_filesz;
    const uint64_t page_end = std::min(AlignUp(file_end, 0x1000), elf.data.size() & ~uint64_t(3));
    if (page_end <= file_end) return file_end;
    for (const Elf64_Phdr &o : elf.phdrs) {
        if (o.p_type != PT_LOAD || &o == &ph) continue;
        if (o.p_offset < page_end && o.p_offset + o.p_filesz > file_end) return file_end;
        const uint64_t v_end = ph.p_vaddr + (page_end - ph.p_offset);
        if (o.p_vaddr < v_end && o.p_vaddr + o.p_memsz > ph.p_vaddr + ph.p_filesz) return file_end;
    }
    if (elf.eh.e_shoff >= file_end && elf.eh.e_shoff < page_end) return file_end;
    if (elf.eh.e_phoff >= file_end && elf.eh.e_phoff < page_end) return file_end;
    for (const sohook::Section &s : elf.sections) {
        if (s.sh.sh_type == SHT_NOBITS || s.sh.sh_size == 0) continue;
        if (s.sh.sh_offset < page_end && s.sh.sh_offset + s.sh.sh_size > file_end) return file_end;
    }
    return page_end;
}

// Find `need` zero bytes, 4-byte aligned, near the end of an executable
// segment: first in the padding after its file content, then in the last page
// of the content itself. This is the offline counterpart of the runtime
// allocator's cave. Ranges already handed out (`used`, each 12 bytes) are
// skipped so several hooks cannot share one relay. `beyond_filesz` tells
// whether the cave lies past p_filesz and the segment must be extended.
bool FindCave(const ElfFile &elf, uint64_t near_vaddr, size_t need,
              const std::vector<uint64_t> &used, uint64_t *cave_vaddr, bool *beyond_filesz,
              std::string *err) {
    auto overlaps = [&](uint64_t v) {
        for (uint64_t u : used) {
            if (v + need > u && v < u + 12) return true;
        }
        return false;
    };
    for (auto it = elf.phdrs.rbegin(); it != elf.phdrs.rend(); ++it) {
        const Elf64_Phdr &ph = *it;
        if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_X)) continue;
        if (ph.p_filesz < 16) continue;
        const uint64_t file_end = ph.p_offset + ph.p_filesz;
        const uint64_t limit = CaveFileLimit(elf, ph);
        const uint64_t from = AlignUp(file_end - std::min<uint64_t>(0x1000, ph.p_filesz), 4);
        for (uint64_t off = limit - need; off + need <= limit; off -= 4) {
            if (off < from) break;
            bool zero = true;
            for (size_t k = 0; k < need; k += 4) {
                uint32_t w = 0;
                if (!elf.ReadAt(off + k, &w, 4) || w != 0) {
                    zero = false;
                    break;
                }
            }
            if (!zero) continue;
            const uint64_t vaddr = ph.p_vaddr + (off - ph.p_offset);
            if (overlaps(vaddr)) continue;
            if (sohook::a64::CanB(static_cast<int64_t>(vaddr) - static_cast<int64_t>(near_vaddr))) {
                *cave_vaddr = vaddr;
                *beyond_filesz = off + need > file_end;
                return true;
            }
        }
    }
    *err = "no executable tail padding within branch reach";
    return false;
}

bool ValidatePatchSite(const ElfFile &elf, uint64_t target, uint32_t count, uint64_t sym_size,
                       std::string *err) {
    uint32_t insns[3] = {0, 0, 0};
    if (!ReadInsns(elf, target, insns, count)) {
        *err = "cannot read the instructions at the target";
        return false;
    }
    if (sym_size != 0 && sym_size < static_cast<uint64_t>(count) * 4) {
        *err = "symbol is smaller than the patch";
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (IsEarlyExit(insns[i])) {
            *err = "target starts with an early control transfer (BR/BLR/RET)";
            return false;
        }
    }
    using namespace arm64;
    const uint32_t first = insns[0];
    if (IsB(first)) {
        const int64_t t = static_cast<int64_t>(target) + DecodeImm26(first);
        if (t == static_cast<int64_t>(target) ||
            (t > static_cast<int64_t>(target) &&
             t < static_cast<int64_t>(target + static_cast<uint64_t>(count) * 4))) {
            *err = "first instruction branches into the patched range";
            return false;
        }
    }
    if (count > 1) {
        for (uint32_t i = 0; i < count; i++) {
            const uint64_t pc = target + i * 4;
            if (IsLdrLiteral(insns[i])) {
                const int64_t lit = static_cast<int64_t>(pc) + DecodeImm19(insns[i]);
                if (lit >= static_cast<int64_t>(target) &&
                    lit < static_cast<int64_t>(target + static_cast<uint64_t>(count) * 4)) {
                    *err = "literal pool would be overwritten by the patch";
                    return false;
                }
            }
            if (IsADR(insns[i]) || IsADRP(insns[i])) {
                const int64_t t = static_cast<int64_t>(pc) +
                                  (IsADR(insns[i]) ? DecodeAdrImm(insns[i]) : DecodeAdrpImm(insns[i]));
                if (t > static_cast<int64_t>(target) &&
                    t < static_cast<int64_t>(target + static_cast<uint64_t>(count) * 4)) {
                    *err = "PC-relative data address would be overwritten by the patch";
                    return false;
                }
            }
        }
    }
    return true;
}

// --- planning --------------------------------------------------------------

struct Plan {
    uint64_t target = 0;
    uint32_t count = 1;
    uint32_t tier = 1;
    std::vector<uint8_t> patch;
    uint64_t relay_vaddr = 0;
    bool relay_beyond_filesz = false;  // relay sits past p_filesz: extend the LOAD
    std::vector<uint8_t> relay;
    uint64_t gate = 0, tramp = 0, handler = 0, slot = 0;
};

// Decide tier and patch length. Only the gate address is needed, which follows
// from the header/gate layout, so this runs before any blob is compiled.
bool PlanHook(const ElfFile &elf, uint64_t target, uint64_t sym_size, uint64_t gate,
              int force_tier, std::vector<uint64_t> *used_caves, Plan *plan,
              std::string *err) {
    uint64_t cave = 0;
    bool beyond = false;
    uint32_t count = 1;
    uint32_t tier = 1;

    auto try_t2 = [&]() -> bool {
        if (!FindCave(elf, target, 12, *used_caves, &cave, &beyond, err)) return false;
        if (!sohook::a64::CanAdrpPages(sohook::a64::PageDelta(gate, cave))) {
            *err = "cave is outside ADRP reach of the payload";
            return false;
        }
        if (!sohook::a64::CanB(static_cast<int64_t>(cave) - static_cast<int64_t>(target))) {
            *err = "cave is outside branch reach";
            return false;
        }
        return true;
    };
    auto setup_t3 = [&]() -> bool {
        count = 3;
        if (sym_size != 0 && sym_size < 12) {
            *err = "target is too small for a 3-instruction patch";
            return false;
        }
        if (HasIncomingRef(elf, target + 4, target + 12)) {
            *err = "another instruction branches into the 3-instruction patch range";
            return false;
        }
        if (!ValidatePatchSite(elf, target, 3, sym_size, err)) return false;
        if (!sohook::a64::CanAdrpPages(sohook::a64::PageDelta(gate, target))) {
            *err = "payload is outside ADRP reach of the target";
            return false;
        }
        return true;
    };

    if (force_tier == 1) {
        tier = 1;
        if (!sohook::a64::CanB(static_cast<int64_t>(gate) - static_cast<int64_t>(target))) {
            *err = "forced tier 1 is out of branch reach";
            return false;
        }
        if (!ValidatePatchSite(elf, target, 1, sym_size, err)) return false;
    } else if (force_tier == 2) {
        tier = 2;
        if (!try_t2()) return false;
        if (!ValidatePatchSite(elf, target, 1, sym_size, err)) return false;
    } else if (force_tier == 3) {
        tier = 3;
        if (!setup_t3()) return false;
    } else if (sohook::a64::CanB(static_cast<int64_t>(gate) - static_cast<int64_t>(target))) {
        tier = 1;
        if (!ValidatePatchSite(elf, target, 1, sym_size, err)) return false;
    } else if (try_t2()) {
        tier = 2;
        if (!ValidatePatchSite(elf, target, 1, sym_size, err)) return false;
    } else {
        tier = 3;
        if (!setup_t3()) return false;
    }

    if (tier == 2) used_caves->push_back(cave);
    plan->target = target;
    plan->count = count;
    plan->tier = tier;
    plan->gate = gate;
    plan->relay_vaddr = tier == 2 ? cave : 0;
    plan->relay_beyond_filesz = tier == 2 && beyond;
    return true;
}

// Emit the entry patch (and the tier-2 relay body) for the final gate address.
bool BuildPatch(Plan *plan, std::string *err) {
    if (plan->tier == 1) {
        const int64_t off = static_cast<int64_t>(plan->gate) - static_cast<int64_t>(plan->target);
        if (!sohook::a64::CanB(off)) {
            *err = "gate is outside branch reach";
            return false;
        }
        uint32_t b = sohook::a64::B(off);
        plan->patch.resize(4);
        std::memcpy(plan->patch.data(), &b, 4);
    } else if (plan->tier == 2) {
        const int64_t off = static_cast<int64_t>(plan->relay_vaddr) - static_cast<int64_t>(plan->target);
        if (!sohook::a64::CanB(off)) {
            *err = "cave is outside branch reach";
            return false;
        }
        uint32_t b = sohook::a64::B(off);
        plan->patch.resize(4);
        std::memcpy(plan->patch.data(), &b, 4);
        uint32_t relay[3];
        sohook::a64::EmitMaterialize(relay, 17, plan->gate, plan->relay_vaddr);
        relay[2] = sohook::a64::Br(17);
        plan->relay.resize(sizeof(relay));
        std::memcpy(plan->relay.data(), relay, sizeof(relay));
    } else {
        uint32_t patch[3];
        sohook::a64::EmitMaterialize(patch, 16, plan->gate, plan->target);
        patch[2] = sohook::a64::Br(16);
        plan->patch.resize(sizeof(patch));
        std::memcpy(plan->patch.data(), patch, sizeof(patch));
    }
    return true;
}

// --- output ----------------------------------------------------------------

void AppendPayload(ElfFile *elf, const Payload &payload, const std::vector<Plan> &plans,
                   uint64_t align) {
    const uint64_t payload_off = AlignUp(elf->data.size(), align);
    elf->data.resize(static_cast<size_t>(payload_off), 0);
    elf->data.insert(elf->data.end(), payload.rx.begin(), payload.rx.end());
    // Trailing zero pages of the RW image (the handler's .bss) need not be in
    // the file: keep p_memsz, shrink p_filesz to the last non-zero byte.
    size_t rw_file = payload.rw.size();
    while (rw_file > 0 && payload.rw[rw_file - 1] == 0) rw_file--;
    rw_file = AlignUp(rw_file, 8);
    if (rw_file > payload.rw.size()) rw_file = payload.rw.size();
    elf->data.insert(elf->data.end(), payload.rw.begin(), payload.rw.begin() + rw_file);

    std::vector<Elf64_Phdr> ph = elf->phdrs;
    Elf64_Phdr *pt_phdr = nullptr;
    for (Elf64_Phdr &p : ph) {
        if (p.p_type == PT_PHDR) {
            pt_phdr = &p;
            break;
        }
    }
    if (!pt_phdr) {
        Elf64_Phdr p{};
        ph.push_back(p);
        pt_phdr = &ph.back();
    }
    pt_phdr->p_type = PT_PHDR;
    pt_phdr->p_flags = PF_R;
    pt_phdr->p_offset = payload_off;
    pt_phdr->p_vaddr = payload.payload_vaddr;
    pt_phdr->p_paddr = payload.payload_vaddr;
    pt_phdr->p_filesz = payload.phdr_size;
    pt_phdr->p_memsz = payload.phdr_size;
    pt_phdr->p_align = 8;

    Elf64_Phdr rx{};
    rx.p_type = PT_LOAD;
    rx.p_flags = PF_R | PF_X;
    rx.p_offset = payload_off;
    rx.p_vaddr = payload.payload_vaddr;
    rx.p_paddr = payload.payload_vaddr;
    rx.p_filesz = payload.rx_size;
    rx.p_memsz = payload.rx_size;
    rx.p_align = align;

    Elf64_Phdr rw{};
    rw.p_type = PT_LOAD;
    rw.p_flags = PF_R | PF_W;
    rw.p_offset = payload_off + payload.rx_size;
    rw.p_vaddr = payload.payload_vaddr + payload.rx_size;
    rw.p_paddr = rw.p_vaddr;
    rw.p_filesz = rw_file;
    rw.p_memsz = payload.rw_size;
    rw.p_align = align;

    ph.push_back(rx);
    ph.push_back(rw);

    elf->eh.e_phoff = payload_off;
    elf->eh.e_phnum = static_cast<uint16_t>(ph.size());
    std::memcpy(elf->data.data(), &elf->eh, sizeof(elf->eh));
    std::memcpy(elf->data.data() + payload_off, ph.data(), ph.size() * sizeof(Elf64_Phdr));
    elf->phdrs = ph;

    // A relay placed past a segment's p_filesz must be mapped from the file in
    // every loader mode (16 KiB app compat copies exactly p_filesz bytes), so
    // grow the LOAD to cover it. p_memsz grows with it; the cave was chosen so
    // this cannot reach the next LOAD. Done before the writes so the vaddr ->
    // offset lookup below sees the extended range.
    bool extended = false;
    for (const Plan &plan : plans) {
        if (!plan.relay_beyond_filesz) continue;
        for (Elf64_Phdr &p : elf->phdrs) {
            if (p.p_type != PT_LOAD || !(p.p_flags & PF_X)) continue;
            // Only the padding of this segment's last page can be grown into.
            const uint64_t page_end = p.p_vaddr + (AlignUp(p.p_offset + p.p_filesz, 0x1000) - p.p_offset);
            if (plan.relay_vaddr < p.p_vaddr || plan.relay_vaddr + plan.relay.size() > page_end) continue;
            const uint64_t end = plan.relay_vaddr + plan.relay.size() - p.p_vaddr;
            if (end > p.p_filesz) {
                p.p_filesz = end;
                if (p.p_memsz < p.p_filesz) p.p_memsz = p.p_filesz;
                extended = true;
            }
        }
    }

    // Patch every target entry (and the tier-2 relays in their caves).
    for (const Plan &plan : plans) {
        uint64_t off = 0;
        if (!elf->VaddrToOffset(plan.target, &off)) Die("target vanished while writing");
        std::memcpy(elf->data.data() + off, plan.patch.data(), plan.patch.size());
        if (plan.tier == 2 && !plan.relay.empty()) {
            uint64_t roff = 0;
            if (!elf->VaddrToOffset(plan.relay_vaddr, &roff)) Die("cave vanished while writing");
            std::memcpy(elf->data.data() + roff, plan.relay.data(), plan.relay.size());
        }
    }

    if (extended) {
        std::memcpy(elf->data.data() + payload_off, elf->phdrs.data(),
                    elf->phdrs.size() * sizeof(Elf64_Phdr));
    }
}

// --- verify ----------------------------------------------------------------

bool FindRegistry(const ElfFile &elf, uint64_t *vaddr, uint64_t *file_off) {
    for (const Elf64_Phdr &ph : elf.phdrs) {
        if (ph.p_type != PT_LOAD) continue;
        const uint64_t start = ph.p_offset;
        const uint64_t end = ph.p_offset + ph.p_filesz;
        if (end < sizeof(uint64_t)) continue;
        for (uint64_t off = AlignUp(start, 8); off + kRegistryHeader <= end; off += 8) {
            uint64_t magic = 0;
            if (!elf.ReadAt(off, &magic, sizeof(magic))) break;
            if (magic == kMagic) {
                *vaddr = ph.p_vaddr + (off - ph.p_offset);
                *file_off = off;
                return true;
            }
        }
    }
    return false;
}

struct RegistryView {
    uint32_t count = 0;
    uint32_t ready = 0;
    uint64_t file_off = 0;
    uint64_t vaddr = 0;
};

bool ReadRegistry(const ElfFile &elf, RegistryView *view) {
    uint64_t off = 0, va = 0;
    if (!FindRegistry(elf, &va, &off)) return false;
    uint32_t count = 0, ready = 0;
    if (!elf.ReadAt(off + 12, &count, 4) || !elf.ReadAt(off + 16, &ready, 4)) return false;
    if (count > 64) return false;
    view->count = count;
    view->ready = ready;
    view->file_off = off;
    view->vaddr = va;
    return true;
}

struct EntryView {
    uint64_t target = 0, gate = 0, tramp = 0, handler = 0, slot = 0, relay = 0;
    uint32_t patch_insns = 0, tier = 0;
    char name[33] = {0};
};

bool ReadEntry(const ElfFile &elf, const RegistryView &reg, uint32_t i, EntryView *e) {
    const uint64_t eoff = reg.file_off + kRegistryHeader + kRegistryEntry * i;
    if (!elf.ReadAt(eoff + 0, &e->target, 8)) return false;
    elf.ReadAt(eoff + 8, &e->gate, 8);
    elf.ReadAt(eoff + 16, &e->tramp, 8);
    elf.ReadAt(eoff + 24, &e->handler, 8);
    elf.ReadAt(eoff + 32, &e->slot, 8);
    elf.ReadAt(eoff + 40, &e->patch_insns, 4);
    elf.ReadAt(eoff + 44, &e->tier, 4);
    elf.ReadAt(eoff + 48, &e->relay, 8);
    elf.ReadAt(eoff + 56, e->name, 32);
    return true;
}

bool Verify(const std::string &path, bool verbose) {
    ElfFile elf;
    std::string err;
    if (!elf.Load(path, &err) || !elf.Parse(&err)) {
        fprintf(stderr, "FAIL: %s\n", err.c_str());
        return false;
    }
    bool ok = true;
    auto check = [&](bool cond, const char *what) {
        if (!cond) {
            fprintf(stderr, "FAIL: %s\n", what);
            ok = false;
        } else if (verbose) {
            printf("  ok: %s\n", what);
        }
    };

    const Elf64_Phdr *pt_phdr = elf.FindPhdr(PT_PHDR);
    check(pt_phdr != nullptr, "PT_PHDR present");
    if (pt_phdr) {
        bool inside = false;
        for (const Elf64_Phdr &ph : elf.phdrs) {
            if (ph.p_type != PT_LOAD) continue;
            if (pt_phdr->p_vaddr >= ph.p_vaddr &&
                pt_phdr->p_vaddr + pt_phdr->p_filesz <= ph.p_vaddr + ph.p_filesz) {
                inside = true;
            }
        }
        check(inside, "PT_PHDR lies inside a PT_LOAD");
        check(pt_phdr->p_offset == elf.eh.e_phoff, "PT_PHDR matches e_phoff");
        check(pt_phdr->p_filesz == sizeof(Elf64_Phdr) * elf.eh.e_phnum, "PT_PHDR covers e_phnum entries");
    }
    for (const Elf64_Phdr &ph : elf.phdrs) {
        if (ph.p_type != PT_LOAD) continue;
        check(ph.p_filesz <= ph.p_memsz, "PT_LOAD filesz <= memsz");
        check(ph.p_offset + ph.p_filesz <= elf.data.size(), "PT_LOAD inside the file");
        check(!((ph.p_flags & PF_W) && (ph.p_flags & PF_X)), "no writable+executable LOAD");
        check((ph.p_offset % 0x1000) == (ph.p_vaddr % 0x1000), "LOAD page congruence");
    }
    // PT_LOADs must not overlap each other (bionic's loader tolerates it,
    // we do not: an overlap means the append went wrong).
    for (size_t i = 0; i < elf.phdrs.size(); i++) {
        if (elf.phdrs[i].p_type != PT_LOAD) continue;
        for (size_t j = i + 1; j < elf.phdrs.size(); j++) {
            if (elf.phdrs[j].p_type != PT_LOAD) continue;
            const uint64_t a0 = elf.phdrs[i].p_vaddr, a1 = a0 + elf.phdrs[i].p_memsz;
            const uint64_t b0 = elf.phdrs[j].p_vaddr, b1 = b0 + elf.phdrs[j].p_memsz;
            check(a1 <= b0 || b1 <= a0, "PT_LOAD ranges do not overlap");
        }
    }
    check(elf.FindSection(SHT_DYNAMIC) != nullptr, "SHT_DYNAMIC present");
    const Elf64_Phdr *pt_dyn = elf.FindPhdr(PT_DYNAMIC);
    const sohook::Section *dyn = elf.FindSection(SHT_DYNAMIC);
    check(pt_dyn && dyn && pt_dyn->p_offset == dyn->sh.sh_offset &&
              pt_dyn->p_filesz == dyn->sh.sh_size,
          "PT_DYNAMIC matches .dynamic");

    RegistryView reg;
    if (ReadRegistry(elf, &reg)) {
        printf("registry: %u hook(s), ready=%u, vaddr=0x%" PRIx64 "\n", reg.count, reg.ready,
               reg.vaddr);
        std::vector<uint64_t> seen_targets;
        for (uint32_t i = 0; i < reg.count; i++) {
            EntryView e;
            if (!ReadEntry(elf, reg, i, &e)) {
                check(false, "registry entry is readable");
                continue;
            }
            printf("  [%u] %-24s target=0x%" PRIx64 " tier=%u patch=%u gate=0x%" PRIx64
                   " tramp=0x%" PRIx64 " handler=0x%" PRIx64 " slot=0x%" PRIx64 "\n",
                   i, e.name, e.target, e.tier, e.patch_insns, e.gate, e.tramp, e.handler, e.slot);

            uint32_t first = 0;
            check(elf.ReadVaddr(e.target, &first, 4), "target is readable");
            // ADRP+ADD at `at` materialising the gate into `reg`.
            auto materialized = [&](uint64_t at, uint32_t r, uint64_t *out) -> bool {
                uint32_t w0 = 0, w1 = 0;
                if (!elf.ReadVaddr(at, &w0, 4) || !elf.ReadVaddr(at + 4, &w1, 4)) return false;
                if ((w0 & 0x9F000000u) != 0x90000000u || (w0 & 31u) != r) return false;
                const uint32_t add = 0x91000000u | (r << 5) | r;
                if ((w1 & ~0xFFC00u) != add) return false;
                *out = ((at & ~uint64_t(0xFFF)) + static_cast<uint64_t>(arm64::DecodeAdrpImm(w0)) +
                        ((w1 >> 10) & 0xFFFu));
                return true;
            };
            if (e.tier == 1 || e.tier == 2) {
                check((first & 0xFC000000u) == 0x14000000u, "entry is a direct B");
                const int64_t off = static_cast<int64_t>(e.target) + arm64::DecodeImm26(first);
                const uint64_t dest = e.tier == 1 ? e.gate : e.relay;
                check(static_cast<uint64_t>(off) == dest, "entry B reaches its gate/relay");
            } else {
                uint64_t dest = 0;
                check(materialized(e.target, 16, &dest), "entry is ADRP/ADD into x16");
                uint32_t br = 0;
                check(elf.ReadVaddr(e.target + 8, &br, 4) && br == sohook::a64::Br(16),
                      "entry ends with BR x16");
                check(dest == e.gate, "entry ADRP/ADD reaches the gate");
            }
            check(std::find(seen_targets.begin(), seen_targets.end(), e.target) == seen_targets.end(),
                  "target is hooked only once");
            seen_targets.push_back(e.target);
            uint64_t slot_value = 0;
            check(elf.ReadVaddr(e.slot, &slot_value, 8), "slot is readable");
            uint64_t dest = e.gate + slot_value;
            check(dest == e.handler || dest == e.tramp, "slot points at handler or trampoline");
            uint32_t t0 = 0;
            check(elf.ReadVaddr(e.tramp, &t0, 4), "trampoline is readable");
            check(t0 == sohook::a64::kBtiC, "trampoline starts with BTI c");
            if (e.tier == 2) {
                uint64_t relay_dest = 0;
                check(materialized(e.relay, 17, &relay_dest), "relay is ADRP/ADD into x17");
                uint32_t br = 0;
                check(elf.ReadVaddr(e.relay + 8, &br, 4) && br == sohook::a64::Br(17),
                      "relay ends with BR x17");
                check(relay_dest == e.gate, "relay reaches the gate");
            }
        }
    } else {
        fprintf(stderr, "FAIL: no sohook registry found\n");
        ok = false;
    }

    printf("%s: %s\n", ok ? "PASS" : "FAIL", path.c_str());
    return ok;
}

// --- CLI -------------------------------------------------------------------

void Usage() {
    fprintf(stderr,
            "sohook - offline ARM64 inline hook patcher\n"
            "\n"
            "  sohook patch <in.so> -o <out.so> <hook>...\n"
            "  sohook verify <file> [-v]\n"
            "  sohook info <file>\n"
            "\n"
            "Each <hook> starts with a target and is followed by its mode; repeat to\n"
            "patch several functions in one pass:\n"
            "  --symbol NAME | --vaddr ADDR[:NAME]   target (starts a new hook)\n"
            "  --handler SYM --source FILE            call a handler; it receives the\n"
            "                                         original via sohook_orig_<target>\n"
            "      [--include DIR]... [--cflag FLAG]...\n"
            "  --return <void|int>                    return a constant\n"
            "  --passthrough                          hook installed, inactive\n"
            "  --force-tier 1|2|3                     pin the patch strategy\n"
            "Options: --dry-run  -v  --ndk DIR\n");
}

int Info(const std::string &path) {
    ElfFile elf;
    std::string err;
    if (!elf.Load(path, &err) || !elf.Parse(&err)) Die(err);
    RegistryView reg;
    if (!ReadRegistry(elf, &reg)) Die("no sohook registry in " + path);
    printf("%u hook(s), ready=%u\n", reg.count, reg.ready);
    for (uint32_t i = 0; i < reg.count; i++) {
        EntryView e;
        if (!ReadEntry(elf, reg, i, &e)) Die("registry entry is unreadable");
        printf("[%u] %s target=0x%" PRIx64 " tier=%u patch=%u gate=0x%" PRIx64
               " tramp=0x%" PRIx64 " handler=0x%" PRIx64 " slot=0x%" PRIx64 "\n",
               i, e.name, e.target, e.tier, e.patch_insns, e.gate, e.tramp, e.handler, e.slot);
    }
    return 0;
}

// Handler hooks that compile from the same source with the same flags share
// one blob (one runtime, one set of defsyms).
struct BlobGroup {
    std::string source;
    std::vector<std::string> includes;
    std::vector<std::string> cflags;
    std::vector<size_t> hooks;              // indices into Options::hooks
    std::vector<std::string> symbols;       // handler symbol per hook, same order
};

int Patch(const Options &opt) {
    ElfFile elf;
    std::string err;
    if (!elf.Load(opt.input, &err) || !elf.Parse(&err)) Die(err);

    RegistryView existing;
    if (ReadRegistry(elf, &existing)) Die("input is already patched by sohook");

    const size_t n = opt.hooks.size();
    if (n == 0) Die("no hooks given (--symbol/--vaddr)");

    // --- resolve targets ----------------------------------------------------
    struct Target {
        std::string name;
        uint64_t vaddr = 0;
        uint64_t sym_size = 0;
    };
    std::vector<Target> targets(n);
    for (size_t i = 0; i < n; i++) {
        const HookOpt &h = opt.hooks[i];
        Target &t = targets[i];
        if (h.have_vaddr) {
            t.vaddr = h.vaddr;
            char buf[32];
            snprintf(buf, sizeof(buf), "vaddr_%" PRIx64, t.vaddr);
            t.name = h.have_name ? h.name : buf;
        } else {
            sohook::Symbol sym;
            if (!elf.FindSymbol(h.symbol, &sym)) Die("symbol not found: " + h.symbol);
            t.vaddr = sym.value;
            t.sym_size = sym.size;
            t.name = h.have_name ? h.name : h.symbol;
        }
        if (!IsExecVaddr(elf, t.vaddr)) Die(t.name + ": target is not inside an executable segment");
        if ((t.vaddr & 3) != 0) Die(t.name + ": target is not 4-byte aligned");
        for (char c : t.name) {
            if (!IsIdentChar(c)) Die(t.name + ": hook name must be a C identifier");
        }
        for (size_t j = 0; j < i; j++) {
            if (targets[j].name == t.name) Die("hook name given twice: " + t.name);
            if (targets[j].vaddr == t.vaddr) Die("target hooked twice: " + t.name);
        }
    }

    // --- blob groups --------------------------------------------------------
    std::vector<BlobGroup> groups;
    std::vector<int> group_of(n, -1);
    for (size_t i = 0; i < n; i++) {
        const HookOpt &h = opt.hooks[i];
        if (h.handler_symbol.empty()) continue;
        if (h.source.empty()) Die("--handler needs --source");
        if (h.have_return || h.passthrough) {
            Die("--handler cannot be combined with --return/--passthrough");
        }
        size_t g = 0;
        for (; g < groups.size(); g++) {
            if (groups[g].source == h.source && groups[g].includes == h.includes &&
                groups[g].cflags == h.cflags) {
                break;
            }
        }
        if (g == groups.size()) {
            BlobGroup ng;
            ng.source = h.source;
            ng.includes = h.includes;
            ng.cflags = h.cflags;
            groups.push_back(ng);
        }
        BlobGroup &grp = groups[g];
        for (size_t k = 0; k < grp.symbols.size(); k++) {
            if (grp.symbols[k] == h.handler_symbol) {
                Die("handler symbol " + h.handler_symbol + " used twice in one source");
            }
        }
        group_of[i] = static_cast<int>(g);
        grp.hooks.push_back(i);
        grp.symbols.push_back(h.handler_symbol);
    }

    sohook::BuildInput in;
    const uint64_t align = MaxLoadAlign(elf);
    in.align = align;
    in.payload_vaddr = AlignUp(MaxLoadEnd(elf), align);
    in.orig_phnum = elf.eh.e_phnum;
    in.has_pt_phdr = elf.FindPhdr(PT_PHDR) != nullptr;
    in.blobs.resize(groups.size());

    // --- pass 1: blob sizes at placeholder addresses -----------------------
    std::string ndk, workdir;
    std::vector<sohook::HandlerBlob> first(groups.size());
    // SOHOOK_KEEP_WORK=1 leaves the compile/link directory behind for debugging.
    const bool keep_work = getenv("SOHOOK_KEEP_WORK") != nullptr;
    auto drop_work = [&]() {
        if (workdir.empty() || keep_work) return;
        std::filesystem::remove_all(workdir);
    };
    // sohook_orig_<name> for a hook that is not installed in this run points
    // at <name>'s own entry, which is still the original code.
    sohook::OrigResolver resolve_orig = [&](const std::string &name, uint64_t *vaddr) {
        sohook::Symbol s;
        if (!elf.FindSymbol(name, &s) || s.value == 0) return false;
        *vaddr = s.value;
        return true;
    };
    auto copy_blob = [&](size_t g, const sohook::HandlerBlob &b) {
        in.blobs[g].text = b.text;
        in.blobs[g].rodata = b.rodata;
        in.blobs[g].data = b.data;
        in.blobs[g].bss_size = b.bss_size;
        in.blobs[g].text_offset = b.text_offset;
        in.blobs[g].rodata_offset = b.rodata_offset;
        in.blobs[g].data_offset = b.data_offset;
        in.blobs[g].bss_offset = b.bss_offset;
    };
    if (!groups.empty()) {
        if (opt.ndk.empty()) {
            if (!sohook::FindNdk(&ndk, &err)) Die(err);
        } else {
            ndk = opt.ndk;
        }
        char tmpl[] = "/tmp/sohook-work-XXXXXX";
        char *dir = mkdtemp(tmpl);
        if (!dir) Die("cannot create a work directory");
        workdir = dir;
        if (keep_work) fprintf(stderr, "work: %s\n", workdir.c_str());
        for (size_t g = 0; g < groups.size(); g++) {
            std::vector<sohook::HandlerDefsym> defs;
            for (size_t k = 0; k < groups[g].hooks.size(); k++) {
                defs.push_back({"sohook_orig_" + targets[groups[g].hooks[k]].name,
                                0x10000000ull + k * 0x100});
            }
            if (!sohook::BuildHandler(groups[g].source, groups[g].symbols, groups[g].includes,
                                      groups[g].cflags, ndk, workdir, 0x10000000ull + g * 0x1000000ull,
                                      0x20000000ull + g * 0x1000000ull,
                                      0x30000000ull + g * 0x1000000ull, defs, resolve_orig,
                                      &first[g], &err)) {
                drop_work();
                Die(err);
            }
            copy_blob(g, first[g]);
            if (keep_work) {
                std::error_code ec;
                fs::copy_file(workdir + "/blob.elf", workdir + "/blob.g" + std::to_string(g) + ".pass1.elf",
                              fs::copy_options::overwrite_existing, ec);
            }
        }
    }

    // --- plan tiers ---------------------------------------------------------
    std::vector<Plan> plans(n);
    std::vector<uint64_t> used_caves;
    for (size_t i = 0; i < n; i++) {
        if (!PlanHook(elf, targets[i].vaddr, targets[i].sym_size,
                      sohook::PayloadGateVaddr(in, i), opt.hooks[i].force_tier, &used_caves,
                      &plans[i], &err)) {
            if (!workdir.empty()) drop_work();
            Die("cannot hook " + targets[i].name + ": " + err);
        }
    }
    for (size_t i = 0; i < n; i++) {
        for (size_t j = i + 1; j < n; j++) {
            const uint64_t a0 = plans[i].target, a1 = a0 + plans[i].count * 4;
            const uint64_t b0 = plans[j].target, b1 = b0 + plans[j].count * 4;
            if (a0 < b1 && b0 < a1) {
                if (!workdir.empty()) drop_work();
                Die("patches for " + targets[i].name + " and " + targets[j].name +
                    " overlap");
            }
        }
    }

    // --- specs --------------------------------------------------------------
    auto make_specs = [&]() -> bool {
        in.hooks.clear();
        for (size_t i = 0; i < n; i++) {
            const HookOpt &h = opt.hooks[i];
            HookSpec spec;
            spec.name = targets[i].name;
            spec.target_vaddr = targets[i].vaddr;
            spec.count = plans[i].count;
            uint32_t insns[3] = {0, 0, 0};
            ReadInsns(elf, targets[i].vaddr, insns, plans[i].count);
            spec.orig_insns.assign(insns, insns + plans[i].count);
            if (h.handler_symbol.empty()) {
                spec.mode = HookMode::Return;
                spec.active_at_load = !h.passthrough;
                if (h.passthrough) {
                    spec.return_void = true;
                } else {
                    if (!h.have_return) {
                        err = targets[i].name + ": one of --handler, --return or --passthrough";
                        return false;
                    }
                    if (!ParseReturn(h.return_value, &spec)) {
                        err = targets[i].name + ": bad --return value: " + h.return_value;
                        return false;
                    }
                }
            } else {
                spec.mode = HookMode::Handler;
                spec.blob = group_of[i];
                const BlobGroup &grp = groups[group_of[i]];
                size_t k = 0;
                while (grp.hooks[k] != i) k++;
                spec.handler_symbol_offset = first[group_of[i]].handler_offsets[k];
                spec.active_at_load = true;
            }
            in.hooks.push_back(spec);
        }
        return true;
    };

    Payload payload;
    if (!make_specs()) {
        if (!workdir.empty()) drop_work();
        Die(err);
    }
    if (!sohook::BuildPayload(in, &payload, &err)) {
        if (!workdir.empty()) drop_work();
        Die(err);
    }

    // --- re-link at the real bases, until the layout is a fixed point ----
    // The blob's layout must not depend on where it is linked: the base is
    // stamped into a data slot (not compiled in), lld runs with --no-relax,
    // and SOHOOK_ORIGINAL reaches originals through materialised pointers (no
    // range-extension thunks). A handler that bypasses those guarantees can
    // still change size between passes; then the placement is recomputed and
    // it is linked again, up to a few times.
    if (!groups.empty()) {
        auto layout_change = [](const sohook::HandlerBlob &a, const sohook::HandlerBlob &b) ->
            const char * {
            if (a.text.size() != b.text.size()) return "text size";
            if (a.rodata.size() != b.rodata.size()) return "rodata size";
            if (a.data.size() != b.data.size()) return "data size";
            if (a.bss_size != b.bss_size) return "bss size";
            if (a.text_offset != b.text_offset) return "text offset";
            if (a.rodata_offset != b.rodata_offset) return "rodata offset";
            if (a.data_offset != b.data_offset) return "data offset";
            if (a.bss_offset != b.bss_offset) return "bss offset";
            if (a.handler_offsets != b.handler_offsets) return "handler offsets";
            return nullptr;
        };
        for (int iter = 0;; iter++) {
            bool changed = false;
            for (size_t g = 0; g < groups.size(); g++) {
                const uint64_t text_base = payload.blobs[g].text_base;
                const uint64_t data_base = payload.blobs[g].data_base;
                std::vector<sohook::HandlerDefsym> defs;
                for (size_t k = 0; k < groups[g].hooks.size(); k++) {
                    defs.push_back({"sohook_orig_" + targets[groups[g].hooks[k]].name,
                                    payload.hooks[groups[g].hooks[k]].tramp_vaddr});
                }
                sohook::HandlerBlob fin;
                if (!sohook::BuildHandler(groups[g].source, groups[g].symbols, groups[g].includes,
                                          groups[g].cflags, ndk, workdir, text_base, data_base,
                                          payload.blobs[g].bss_base, defs, resolve_orig, &fin,
                                          &err)) {
                    drop_work();
                    Die(err);
                }
                const char *what = layout_change(fin, first[g]);
                if (what) {
                    changed = true;
                    if (iter == 3) {
                        drop_work();
                        Die(std::string("handler layout does not settle (") + what + ", blob " +
                            std::to_string(g) + "); avoid direct calls to sohook_orig_* and "
                                                "address-dependent code in the handler");
                    }
                }
                first[g] = fin;
                copy_blob(g, fin);
            }
            // Always lay the payload out again: the bytes just linked at the
            // real bases are the ones that must go into the file.
            if (!make_specs()) {
                drop_work();
                Die(err);
            }
            Payload next;
            if (!sohook::BuildPayload(in, &next, &err)) {
                drop_work();
                Die(err);
            }
            for (size_t g = 0; g < groups.size(); g++) {
                if (next.blobs[g].text_base != payload.blobs[g].text_base ||
                    next.blobs[g].data_base != payload.blobs[g].data_base ||
                    next.blobs[g].bss_base != payload.blobs[g].bss_base) {
                    drop_work();
                    Die("handler placement moved while re-linking (blob " + std::to_string(g) + ")");
                }
            }
            payload = std::move(next);
            if (!changed) break;
        }
        drop_work();
    }

    std::vector<sohook::HookFinal> finals(n);
    for (size_t i = 0; i < n; i++) {
        finals[i].target_vaddr = plans[i].target;
        finals[i].patch_insns = plans[i].count;
        finals[i].tier = plans[i].tier;
        finals[i].relay_vaddr = plans[i].relay_vaddr;
        finals[i].name = targets[i].name;
    }
    sohook::FillRegistry(&payload, finals, true);

    for (size_t i = 0; i < n; i++) {
        plans[i].gate = payload.hooks[i].gate_vaddr;
        plans[i].tramp = payload.hooks[i].tramp_vaddr;
        plans[i].handler = payload.hooks[i].handler_vaddr;
        plans[i].slot = payload.hooks[i].slot_vaddr;
        if (!BuildPatch(&plans[i], &err)) Die(targets[i].name + ": " + err);
    }

    printf("payload  vaddr=0x%" PRIx64 " rx=0x%" PRIx64 " rw=0x%" PRIx64 " align=0x%" PRIx64
           " (%zu hook%s)\n",
           in.payload_vaddr, payload.rx_size, payload.rw_size, align, n, n == 1 ? "" : "s");
    for (size_t i = 0; i < n; i++) {
        printf("  %-24s target=0x%" PRIx64 " (%u insn%s)  tier=%u%s\n", targets[i].name.c_str(),
               plans[i].target, plans[i].count, plans[i].count == 1 ? "" : "s", plans[i].tier,
               plans[i].tier == 2 ? " (relay in executable tail padding)" : "");
        printf("  %-24s gate=0x%" PRIx64 " trampoline=0x%" PRIx64 " handler=0x%" PRIx64
               " slot=0x%" PRIx64 "%s\n",
               "", plans[i].gate, plans[i].tramp, plans[i].handler, plans[i].slot,
               opt.hooks[i].passthrough ? " (inactive: slot -> trampoline)" : "");
    }

    if (opt.dry_run) {
        printf("dry run: no file written\n");
        return 0;
    }

    AppendPayload(&elf, payload, plans, align);
    if (!elf.Save(opt.output, &err)) Die(err);
    printf("wrote    %s (%zu bytes)\n", opt.output.c_str(), elf.data.size());
    return Verify(opt.output, opt.verbose) ? 0 : 1;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        Usage();
        return 2;
    }
    std::string cmd = argv[1];
    if (cmd == "verify" || cmd == "info") {
        bool verbose = false;
        std::string path;
        for (int i = 2; i < argc; i++) {
            std::string a = argv[i];
            if (a == "-v") verbose = true;
            else if (path.empty()) path = a;
            else Die("unexpected argument: " + a);
        }
        if (path.empty()) {
            Usage();
            return 2;
        }
        if (cmd == "info") return Info(path);
        return Verify(path, verbose) ? 0 : 1;
    }
    if (cmd != "patch") {
        Usage();
        return 2;
    }

    Options opt;
    auto need_hook = [&](const std::string &what) -> HookOpt & {
        if (opt.hooks.empty()) Die(std::string(what) + " must follow --symbol/--vaddr");
        return opt.hooks.back();
    };
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&](const char *what) -> std::string {
            if (i + 1 >= argc) Die(std::string(what) + " needs a value");
            return argv[++i];
        };
        if (a == "-o" || a == "--output") opt.output = next("-o");
        else if (a == "--symbol") {
            HookOpt h;
            h.symbol = next("--symbol");
            if (h.symbol.empty()) Die("empty --symbol");
            opt.hooks.push_back(h);
        } else if (a == "--vaddr") {
            std::string v = next("--vaddr");
            HookOpt h;
            std::string addr = v;
            size_t colon = v.find(':');
            if (colon != std::string::npos) {
                addr = v.substr(0, colon);
                h.name = v.substr(colon + 1);
                h.have_name = true;
            }
            bool ok = false;
            h.vaddr = ParseUint(addr, &ok);
            if (!ok) Die("bad --vaddr: " + v);
            h.have_vaddr = true;
            opt.hooks.push_back(h);
        } else if (a == "--handler") need_hook("--handler").handler_symbol = next("--handler");
        else if (a == "--source" || a == "-s") need_hook("--source").source = next("--source");
        else if (a == "--include" || a == "-I") need_hook("--include").includes.push_back(next("--include"));
        else if (a == "--cflag") need_hook("--cflag").cflags.push_back(next("--cflag"));
        else if (a == "--return") {
            HookOpt &h = need_hook("--return");
            h.return_value = next("--return");
            h.have_return = true;
        }
        else if (a == "--passthrough") need_hook("--passthrough").passthrough = true;
        else if (a == "--force-tier") {
            bool ok = false;
            uint64_t t = ParseUint(next("--force-tier"), &ok);
            if (!ok || t < 1 || t > 3) Die("bad --force-tier");
            need_hook("--force-tier").force_tier = static_cast<int>(t);
        }
        else if (a == "--dry-run") opt.dry_run = true;
        else if (a == "-v" || a == "--verbose") opt.verbose = true;
        else if (a == "--ndk") opt.ndk = next("--ndk");
        else if (!a.empty() && a[0] == '-') Die("unknown option: " + a);
        else if (opt.input.empty()) opt.input = a;
        else Die("unexpected argument: " + a);
    }
    if (opt.input.empty()) Die("no input file");
    if (opt.output.empty() && !opt.dry_run) Die("no output file (-o)");
    return Patch(opt);
}
