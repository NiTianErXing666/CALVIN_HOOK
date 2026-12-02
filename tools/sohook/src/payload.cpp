#include "payload.h"

#include <cstring>

#include "arm64_emit.h"
#include "relocator_static.h"

namespace sohook {

namespace {

constexpr uint64_t kMagic = 0x31304B4F4F484F53ull;  // "SOHOOK01"
constexpr uint32_t kVersion = 1;
constexpr size_t kRegistryHeader = 24;
constexpr size_t kRegistryEntry = 88;

void Align(std::vector<uint8_t> *v, size_t a) {
    while (v->size() % a != 0) v->push_back(0);
}

void PushWord(std::vector<uint8_t> *v, uint32_t inst) {
    uint8_t b[4];
    std::memcpy(b, &inst, 4);
    v->insert(v->end(), b, b + 4);
}

// mov x0, #value, expanded to movz/movk when it does not fit in 16 bits.
void EmitMovX0(std::vector<uint8_t> *v, uint64_t value) {
    const uint32_t lo = static_cast<uint32_t>(value & 0xFFFF);
    const uint32_t w1 = static_cast<uint32_t>((value >> 16) & 0xFFFF);
    const uint32_t w2 = static_cast<uint32_t>((value >> 32) & 0xFFFF);
    const uint32_t w3 = static_cast<uint32_t>((value >> 48) & 0xFFFF);
    if ((value >> 16) == 0) {
        PushWord(v, a64::MovzX(0, lo, 0));
    } else if ((value >> 32) == 0) {
        PushWord(v, a64::MovzX(0, lo, 0));
        PushWord(v, a64::MovkX(0, w1, 1));
    } else if ((value >> 48) == 0) {
        PushWord(v, a64::MovzX(0, lo, 0));
        PushWord(v, a64::MovkX(0, w1, 1));
        PushWord(v, a64::MovkX(0, w2, 2));
    } else {
        PushWord(v, a64::MovzX(0, lo, 0));
        PushWord(v, a64::MovkX(0, w1, 1));
        PushWord(v, a64::MovkX(0, w2, 2));
        PushWord(v, a64::MovkX(0, w3, 3));
    }
}

}  // namespace

uint64_t PayloadPhdrSize(const BuildInput &in) {
    return (static_cast<uint64_t>(in.orig_phnum) + (in.has_pt_phdr ? 0 : 1) + 2) * sizeof(Elf64_Phdr);
}

uint64_t PayloadGateVaddr(const BuildInput &in, size_t index) {
    uint64_t off = PayloadPhdrSize(in);
    off = (off + 15) / 16 * 16;
    for (size_t i = 0; i <= index; i++) {
        off = (off + 15) / 16 * 16;
        if (i != index) off += 24;  // gate size
    }
    return in.payload_vaddr + off;
}

bool BuildPayload(const BuildInput &in, Payload *out, std::string *err) {
    const size_t n = in.hooks.size();
    if (n == 0) {
        *err = "no hooks";
        return false;
    }
    out->rx.clear();
    out->rw.clear();
    out->hooks.clear();
    out->hooks.resize(n);
    out->blobs.clear();
    out->blobs.resize(in.blobs.size());
    out->payload_vaddr = in.payload_vaddr;

    // --- RX: program headers, gates, trampolines ----------------------------
    out->phdr_size = PayloadPhdrSize(in);
    out->rx.assign(static_cast<size_t>(out->phdr_size), 0);
    Align(&out->rx, 16);

    for (size_t i = 0; i < n; i++) {
        Align(&out->rx, 16);
        out->hooks[i].gate_vaddr = in.payload_vaddr + out->rx.size();
        out->rx.insert(out->rx.end(), 24, 0);  // filled once the slot address is known
    }

    for (size_t i = 0; i < n; i++) {
        const HookSpec &h = in.hooks[i];
        Align(&out->rx, 16);
        HookLayout &lay = out->hooks[i];
        lay.tramp_vaddr = in.payload_vaddr + out->rx.size();
        PushWord(&out->rx, a64::kBtiC);
        StaticReloc rel = RelocateStatic(h.orig_insns.data(), h.count, h.target_vaddr,
                                         lay.tramp_vaddr + 4,
                                         h.target_vaddr + static_cast<uint64_t>(h.count) * 4);
        if (!rel.valid) {
            *err = "cannot relocate " + h.name + ": " + rel.error;
            return false;
        }
        out->rx.insert(out->rx.end(), rel.code.begin(), rel.code.end());
        lay.tramp_bytes.assign(out->rx.begin() + static_cast<ptrdiff_t>(lay.tramp_vaddr - in.payload_vaddr),
                               out->rx.end());
    }

    // Return-mode stubs (one per hook).
    for (size_t i = 0; i < n; i++) {
        const HookSpec &h = in.hooks[i];
        if (h.mode != HookMode::Return) continue;
        Align(&out->rx, 16);
        const uint64_t base = in.payload_vaddr + out->rx.size();
        PushWord(&out->rx, a64::kBtiC);
        if (!h.return_void) EmitMovX0(&out->rx, h.return_value);
        PushWord(&out->rx, a64::Ret());
        out->hooks[i].handler_vaddr = base;
    }

    // Handler blobs, each placed once and shared by the hooks that use it.
    // Mirror lld's layout byte for byte: padding before .text, the gap to
    // .rodata, all zero-filled, so absolute references hold.
    for (size_t b = 0; b < in.blobs.size(); b++) {
        const BlobSpec &blob = in.blobs[b];
        if (blob.text.empty()) {
            *err = "handler blob has no code";
            return false;
        }
        Align(&out->rx, 64);
        const uint64_t base = in.payload_vaddr + out->rx.size();
        out->blobs[b].text_base = base;
        const uint64_t text_end = blob.text_offset + blob.text.size();
        if (blob.text_offset > 64 || text_end > blob.rodata_offset) {
            *err = "handler blob has an inconsistent section map";
            return false;
        }
        out->rx.resize(out->rx.size() + blob.text_offset, 0);
        out->rx.insert(out->rx.end(), blob.text.begin(), blob.text.end());
        out->rx.resize(out->rx.size() + (blob.rodata_offset - text_end), 0);
        out->rx.insert(out->rx.end(), blob.rodata.begin(), blob.rodata.end());
    }

    Align(&out->rx, static_cast<size_t>(in.align));
    out->rx_size = out->rx.size();

    // --- RW: registry, slots, handler data ---------------------------------
    out->rw_vaddr = in.payload_vaddr + out->rx_size;
    out->registry_vaddr = out->rw_vaddr;
    out->rw.assign(kRegistryHeader + kRegistryEntry * n, 0);
    Align(&out->rw, 8);
    const size_t slot_off = out->rw.size();
    out->rw.resize(slot_off + 8 * n, 0);
    out->slot_vaddrs.clear();
    for (size_t i = 0; i < n; i++) {
        out->hooks[i].slot_vaddr = out->rw_vaddr + slot_off + i * 8;
        out->slot_vaddrs.push_back(out->hooks[i].slot_vaddr);
    }
    // Every blob's .data first, every .bss after: the zero-filled .bss
    // regions then end the RW image and stay out of the file (see AppendPayload).
    for (size_t b = 0; b < in.blobs.size(); b++) {
        const BlobSpec &blob = in.blobs[b];
        Align(&out->rw, 64);
        out->blobs[b].data_base = out->rw_vaddr + out->rw.size();
        if (blob.data_offset > 64) {
            *err = "handler blob has an inconsistent data map";
            return false;
        }
        out->rw.resize(out->rw.size() + blob.data_offset, 0);
        out->rw.insert(out->rw.end(), blob.data.begin(), blob.data.end());
    }
    for (size_t b = 0; b < in.blobs.size(); b++) {
        const BlobSpec &blob = in.blobs[b];
        Align(&out->rw, 64);
        out->blobs[b].bss_base = out->rw_vaddr + out->rw.size();
        if (blob.bss_offset > 64) {
            *err = "handler blob has an inconsistent bss map";
            return false;
        }
        out->rw.resize(out->rw.size() + blob.bss_offset, 0);
        out->rw.insert(out->rw.end(), blob.bss_size, 0);
    }
    out->rw_size = out->rw.size();

    // Handler hooks point into their blob.
    for (size_t i = 0; i < n; i++) {
        const HookSpec &h = in.hooks[i];
        if (h.mode != HookMode::Handler) continue;
        if (h.blob < 0 || static_cast<size_t>(h.blob) >= out->blobs.size()) {
            *err = "hook " + h.name + " has no handler blob";
            return false;
        }
        out->hooks[i].handler_vaddr = out->blobs[h.blob].text_base + h.handler_symbol_offset;
        out->hooks[i].handler_data_vaddr = out->blobs[h.blob].data_base;
    }

    // --- Gates and slot contents ------------------------------------------
    for (size_t i = 0; i < n; i++) {
        const HookSpec &h = in.hooks[i];
        HookLayout &lay = out->hooks[i];
        const uint64_t gate = lay.gate_vaddr;
        const uint64_t slot = lay.slot_vaddr;
        const uint64_t dest = h.active_at_load ? lay.handler_vaddr : lay.tramp_vaddr;
        const uint64_t value = dest - gate;

        std::memcpy(out->rw.data() + (slot - out->rw_vaddr), &value, sizeof(value));

        uint32_t code[6] = {
            a64::kBtiC,
            a64::Adr(16, -4),  // the ADR sits at gate+4; target is gate itself
            a64::Adrp(17, a64::PageDelta(slot, gate + 8)),  // the ADRP sits at gate+8
            a64::LdrX(18, 17, static_cast<uint32_t>(slot & 0xFFF)),
            a64::AddReg(16, 16, 18),
            a64::Br(16),
        };
        lay.gate_bytes.resize(sizeof(code));
        std::memcpy(lay.gate_bytes.data(), code, sizeof(code));
        const size_t off = static_cast<size_t>(gate - in.payload_vaddr);
        std::memcpy(out->rx.data() + off, lay.gate_bytes.data(), lay.gate_bytes.size());
    }
    return true;
}

void FillRegistry(Payload *payload, const std::vector<HookFinal> &finals, bool ready) {
    uint8_t *p = payload->rw.data();
    const size_t n = payload->hooks.size();
    std::memcpy(p, &kMagic, sizeof(kMagic));
    uint32_t version = kVersion;
    uint32_t count = static_cast<uint32_t>(n);
    uint32_t ready32 = ready ? 1u : 0u;
    uint32_t flags = 0;
    std::memcpy(p + 8, &version, 4);
    std::memcpy(p + 12, &count, 4);
    std::memcpy(p + 16, &ready32, 4);
    std::memcpy(p + 20, &flags, 4);
    for (size_t i = 0; i < n && i < finals.size(); i++) {
        uint8_t *e = p + kRegistryHeader + kRegistryEntry * i;
        const HookLayout &lay = payload->hooks[i];
        uint64_t target = finals[i].target_vaddr;
        uint64_t gate = lay.gate_vaddr;
        uint64_t tramp = lay.tramp_vaddr;
        uint64_t handler = lay.handler_vaddr;
        uint64_t slot = lay.slot_vaddr;
        uint32_t patch_insns = finals[i].patch_insns;
        uint32_t tier = finals[i].tier;
        uint64_t relay = finals[i].relay_vaddr;
        std::memcpy(e + 0, &target, 8);
        std::memcpy(e + 8, &gate, 8);
        std::memcpy(e + 16, &tramp, 8);
        std::memcpy(e + 24, &handler, 8);
        std::memcpy(e + 32, &slot, 8);
        std::memcpy(e + 40, &patch_insns, 4);
        std::memcpy(e + 44, &tier, 4);
        std::memcpy(e + 48, &relay, 8);
        std::memset(e + 56, 0, 32);
        std::strncpy(reinterpret_cast<char *>(e + 56), finals[i].name.c_str(), 31);
    }
}

}  // namespace sohook
