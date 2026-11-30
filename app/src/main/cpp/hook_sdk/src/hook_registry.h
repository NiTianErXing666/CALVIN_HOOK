#pragma once

#include <cstdint>
#include <mutex>
#include <vector>

// One installed inline hook.
struct HookEntry {
    uintptr_t target = 0;      // address of the hooked function
    void *trampoline = nullptr; // relocated first instruction + branch back
    uint32_t original_inst = 0; // instruction that was overwritten
    uint32_t patch_inst = 0;    // instruction written over it
};

// Installed hooks. All access goes through mutex(), so install/uninstall and
// lookups from different threads are serialized.
class HookRegistry {
public:
    static HookRegistry &Shared() {
        static HookRegistry instance;
        return instance;
    }

    std::mutex &mutex() { return mutex_; }

    // Caller holds the lock.
    HookEntry *Find(uintptr_t target) {
        for (auto &entry : entries_) {
            if (entry.target == target) return &entry;
        }
        return nullptr;
    }

    // Caller holds the lock.
    void Add(const HookEntry &entry) { entries_.push_back(entry); }

    // Caller holds the lock. Moves the entry out and drops it from the registry.
    bool Remove(uintptr_t target, HookEntry *out) {
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->target == target) {
                *out = *it;
                entries_.erase(it);
                return true;
            }
        }
        return false;
    }

private:
    HookRegistry() = default;

    std::mutex mutex_;
    std::vector<HookEntry> entries_;
};
