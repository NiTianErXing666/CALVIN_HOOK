#include "hook_sdk.h"

#include "arm64_constants.h"
#include "code_patch.h"
#include "hook_registry.h"
#include "logging.h"
#include "memory_allocator.h"
#include "memory_map.h"
#include "relocator.h"

#include <atomic>
#include <cstring>

namespace {

// The entry's patch is a single direct B, which reaches +/-128 MB, so whatever
// it jumps to must sit within that. Placement goes in three steps:
//   1. within 64 MB of the target, the common case;
//   2. anywhere inside B reach (+/-128 MB), where the trampoline's own branch
//      back to the caller still fits;
//   3. anywhere in the address space, with a relay next to the target taking
//      the entry's B and an absolute branch carrying control back. The
//      trampoline's return branch is absolute in this case as well.
constexpr size_t kTrampolineNearRange = 64u << 20;
// Room for any one relocated instruction, its literal and the branch back.
constexpr size_t kTrampolineSize = 64;
constexpr size_t kRelaySize = 32;  // LDR X17, =address ; BR X17 (+ literal)
// A stub only has to be reachable from the target with a B; back off one page
// so the offset stays strictly inside the range.
constexpr size_t kStubRange = static_cast<size_t>(arm64::kBRange) - 65536;
constexpr size_t kReachRange = kStubRange;
constexpr size_t kRelayRange = kStubRange;

// Room for a jump within B reach of `target`: a mapped page, or the zero padding at the
// end of an executable mapping when the window is too full for even one page.
void *PlaceWithinReach(ExecMemoryAllocator &allocator, size_t size, uintptr_t target,
                       size_t range) {
    if (void *place = allocator.Alloc(size, target, range)) return place;
    return allocator.AllocInCave(size, target, range);
}

// B from `from` to `to`, or 0 when out of reach.
uint32_t TryEncodeB(uintptr_t from, uintptr_t to) {
    const int64_t offset = static_cast<int64_t>(to) - static_cast<int64_t>(from);
    if (!arm64::InRange(offset, arm64::kBRange)) return 0;
    return arm64::kB | arm64::EncodeImm26(offset);
}

}  // namespace

int HookInstall(void *target, void *replace, void **orig_func) {
    if (!target || !replace || !orig_func) return HOOK_ERR_ARG;
    const uintptr_t src = reinterpret_cast<uintptr_t>(target);
    const uintptr_t dst = reinterpret_cast<uintptr_t>(replace);
    if ((src | dst) & 3) return HOOK_ERR_ARG;

    auto &registry = HookRegistry::Shared();
    std::lock_guard lock(registry.mutex());
    if (registry.Find(src)) {
        LOGE("HookInstall: %p is already hooked", target);
        return HOOK_ERR_ALREADY_HOOKED;
    }

    MemoryRegion region{};
    if (!QueryMemoryRegion(src, region) || !region.readable || !region.executable) {
        LOGE("HookInstall: %p is not in a readable, executable mapping", target);
        return HOOK_ERR_NOT_EXECUTABLE;
    }

    // Only the first instruction is ever overwritten, so it is always a whole
    // instruction and nothing after the entry (literal pools included) is touched.
    const uint32_t original = *reinterpret_cast<const uint32_t *>(src);

    auto &allocator = ExecMemoryAllocator::Shared();

    // The trampoline holds the relocated instruction and the branch back to the
    // instruction after the entry. Near first; still inside B reach when that
    // window is full; anywhere in the address space with a relay beside the
    // target when not even B reach has room.
    void *trampoline = allocator.Alloc(kTrampolineSize, src, kTrampolineNearRange);
    void *relay = nullptr;
    if (!trampoline) trampoline = allocator.Alloc(kTrampolineSize, src, kReachRange);
    if (!trampoline) {
        trampoline = allocator.AllocAnywhere(kTrampolineSize);
        if (!trampoline) {
            LOGE("HookInstall: no executable memory anywhere for %p", target);
            return HOOK_ERR_ALLOC;
        }
        relay = PlaceWithinReach(allocator, kRelaySize, src, kRelayRange);
        if (!relay) {
            LOGE("HookInstall: no room for a relay near %p either", target);
            return HOOK_ERR_ALLOC;
        }
    }

    arm64::RelocatedCode code =
        arm64::RelocateInstructions(src, 1, reinterpret_cast<uintptr_t>(trampoline), src + 4);
    if (!code.valid || code.code.size() > kTrampolineSize) {
        LOGE("HookInstall: cannot relocate %p (first instruction 0x%08x)", target, original);
        return HOOK_ERR_UNSUPPORTED;
    }
    if (!allocator.Write(trampoline, code.code.data(), code.code.size())) {
        return HOOK_ERR_PROTECT;
    }

    // The entry gets a single B, which other threads can never see half-written.
    // A replacement within B range is jumped to directly; otherwise a stub nearby
    // holds the absolute address. The relay is that stub when the trampoline had
    // to go far: the trampoline (as *orig_func) or the replacement itself.
    uint32_t patch = TryEncodeB(src, dst);
    if (!patch) {
        void *stub = relay;
        if (!stub) {
            const std::vector<uint8_t> stub_code = arm64::BuildAbsoluteJump(dst);
            stub = PlaceWithinReach(allocator, stub_code.size(), src, kStubRange);
            if (!stub) {
                LOGE("HookInstall: no room for a jump stub near %p", target);
                return HOOK_ERR_ALLOC;
            }
            if (!allocator.Write(stub, stub_code.data(), stub_code.size())) {
                return HOOK_ERR_PROTECT;
            }
        } else {
            const std::vector<uint8_t> hand = arm64::BuildAbsoluteJump(dst);
            if (!allocator.Write(relay, hand.data(), hand.size())) {
                return HOOK_ERR_PROTECT;
            }
        }
        patch = TryEncodeB(src, reinterpret_cast<uintptr_t>(stub));
        if (!patch) return HOOK_ERR_ALLOC;
    }

    // A replacement typically calls *orig_func as soon as it is entered, so it
    // has to be published before other threads can start jumping to the replacement.
    *orig_func = trampoline;
    std::atomic_thread_fence(std::memory_order_release);

    if (PatchCode(target, &patch, sizeof(patch)) != 0) {
        *orig_func = nullptr;
        return HOOK_ERR_PROTECT;
    }

    HookEntry entry;
    entry.target = src;
    entry.trampoline = trampoline;
    entry.original_inst = original;
    entry.patch_inst = patch;
    registry.Add(entry);

    LOGI("HookInstall: %p -> %p (trampoline %p%s, patch 0x%08x)", target, replace, trampoline,
         relay ? ", relayed" : "", patch);

    LOGI("HookInstall: %p -> %p (trampoline %p, patch 0x%08x)", target, replace, trampoline, patch);
    return HOOK_OK;
}
int HookUninstall(void *target) {
    if (!target) return HOOK_ERR_ARG;
    const uintptr_t src = reinterpret_cast<uintptr_t>(target);

    auto &registry = HookRegistry::Shared();
    std::lock_guard lock(registry.mutex());

    HookEntry entry;
    if (!registry.Remove(src, &entry)) {
        LOGE("HookUninstall: %p is not hooked", target);
        return HOOK_ERR_NOT_FOUND;
    }

    if (PatchCode(target, &entry.original_inst, sizeof(entry.original_inst)) != 0) {
        registry.Add(entry);  // still hooked
        return HOOK_ERR_PROTECT;
    }

    // The trampoline is left in place on purpose: a thread that entered it
    // before the restore may still be running it.
    LOGI("HookUninstall: %p restored", target);
    return HOOK_OK;
}

int HookIsHooked(void *target) {
    if (!target) return 0;
    auto &registry = HookRegistry::Shared();
    std::lock_guard lock(registry.mutex());
    return registry.Find(reinterpret_cast<uintptr_t>(target)) != nullptr;
}

const char *HookStrError(int code) {
    switch (code) {
        case HOOK_OK: return "success";
        case HOOK_ERR_ARG: return "invalid argument";
        case HOOK_ERR_ALREADY_HOOKED: return "target already hooked";
        case HOOK_ERR_NOT_EXECUTABLE: return "target not in executable memory";
        case HOOK_ERR_UNSUPPORTED: return "instruction cannot be relocated";
        case HOOK_ERR_ALLOC: return "no executable memory near target";
        case HOOK_ERR_PROTECT: return "memory protection change failed";
        case HOOK_ERR_NOT_FOUND: return "target not hooked";
        default: return "unknown error";
    }
}
