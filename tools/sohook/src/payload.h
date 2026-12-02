#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "elf_image.h"

namespace sohook {

enum class HookMode { Return, Handler };

// One compiled handler blob (a self-contained freestanding image linked at
// fixed bases). It was linked with `text_base` = the address its .text is
// placed at, `data_base` = its .data placement and `bss_base` = its .bss
// placement; the *_offset fields mirror what lld actually did (it pads to
// section alignment), so the bytes must be laid out at exactly those offsets
// for the blob's absolute references to hold.
struct BlobSpec {
    std::vector<uint8_t> text;
    std::vector<uint8_t> rodata;
    std::vector<uint8_t> data;
    size_t bss_size = 0;
    uint64_t text_offset = 0;    // .text   - text_base
    uint64_t rodata_offset = 0;  // .rodata - text_base
    uint64_t data_offset = 0;    // .data   - data_base (0 if no .data)
    uint64_t bss_offset = 0;     // .bss    - bss_base
};

struct HookSpec {
    std::string name;
    uint64_t target_vaddr = 0;
    std::vector<uint32_t> orig_insns;  // first `count` instructions at target
    uint32_t count = 1;

    HookMode mode = HookMode::Return;
    uint64_t return_value = 0;
    bool return_void = false;

    // Handler mode: index into BuildInput::blobs and the hook function's
    // offset from that blob's text_base.
    int blob = -1;
    uint64_t handler_symbol_offset = 0;
    bool active_at_load = true;  // slot points at the handler in the file
};

struct BlobLayout {
    uint64_t text_base = 0;  // where the blob's text_base lands in the file
    uint64_t data_base = 0;
    uint64_t bss_base = 0;
};

struct HookLayout {
    uint64_t gate_vaddr = 0;
    uint64_t tramp_vaddr = 0;
    uint64_t handler_vaddr = 0;
    uint64_t slot_vaddr = 0;
    uint64_t handler_data_vaddr = 0;
    std::vector<uint8_t> gate_bytes;
    std::vector<uint8_t> tramp_bytes;
};

struct Payload {
    std::vector<uint8_t> rx;
    std::vector<uint8_t> rw;
    uint64_t payload_vaddr = 0;
    uint64_t rx_size = 0;  // padded to the load alignment
    uint64_t rw_vaddr = 0;
    uint64_t rw_size = 0;
    uint64_t phdr_size = 0;
    uint64_t registry_vaddr = 0;
    std::vector<uint64_t> slot_vaddrs;
    std::vector<HookLayout> hooks;
    std::vector<BlobLayout> blobs;
};

struct BuildInput {
    uint64_t payload_vaddr = 0;
    uint64_t align = 0x1000;
    uint32_t orig_phnum = 0;
    bool has_pt_phdr = false;
    std::vector<BlobSpec> blobs;
    std::vector<HookSpec> hooks;
};

// Gate addresses follow from the header/gate layout alone, so the patch tier
// can be planned before any blob is compiled.
uint64_t PayloadPhdrSize(const BuildInput &in);
uint64_t PayloadGateVaddr(const BuildInput &in, size_t index);

// Lay out the payload (phdr table, gates, trampolines, handler blobs,
// registry, slots). Fills `payload->hooks[i]`/`blobs[b]` but leaves the
// registry entries to the caller, because the patch tier is decided later.
bool BuildPayload(const BuildInput &in, Payload *out, std::string *err);

// Rewrite the registry in `payload` once every hook's tier/patch is known.
struct HookFinal {
    uint64_t target_vaddr = 0;
    uint32_t patch_insns = 1;
    uint32_t tier = 1;
    uint64_t relay_vaddr = 0;
    std::string name;
};
void FillRegistry(Payload *payload, const std::vector<HookFinal> &finals, bool ready);

}  // namespace sohook
