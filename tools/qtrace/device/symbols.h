#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace qtrace {

struct SymHit {
    std::string module;       // basename, e.g. "libc.so"
    uint64_t module_base = 0;
    std::string symbol;       // closest preceding STT_FUNC, may be empty
    uint64_t symbol_addr = 0;
    uint64_t offset = 0;      // addr - symbol_addr
};

// Address -> module + symbol for this process. Parses /proc/self/maps and,
// lazily, each module's ELF .symtab (preferred) / .dynsym.
class Symbolizer {
public:
    void Refresh();
    bool Lookup(uint64_t addr, SymHit* hit);
    // Load base/end of the first mapping whose basename equals `name`.
    bool BaseOf(const std::string& name, uint64_t* base, uint64_t* end);

    // Never fails: writes "libfoo.so+0x1a4 foo+0x8" or "0x7f...".
    void Format(uint64_t addr, char* out, size_t cap);

private:
    struct Module {
        std::string path;
        std::string name;
        uint64_t base = 0;
        uint64_t end = 0;
        bool loaded = false;
        bool elf_ok = false;     // the file parsed as an ELF with a symbol table
        uint64_t plt_start = 0;  // .plt/.plt.sec range, 0 when absent
        uint64_t plt_end = 0;
        // Sorted by address; only STT_FUNC symbols.
        std::vector<std::pair<uint64_t, std::string>> symbols;
    };

    void LoadModule(Module* m);

    std::recursive_mutex mutex_;  // Lookup may trigger Refresh
    std::vector<Module> modules_;
    uint64_t last_refresh_ms_ = 0;
};

}  // namespace qtrace
