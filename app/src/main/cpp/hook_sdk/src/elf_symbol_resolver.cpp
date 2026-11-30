#include "elf_symbol_resolver.h"
#include "hook_sdk.h"
#include "logging.h"
#include "xz/xz_dec.h"

#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__LP64__)
using ElfW_Ehdr = Elf64_Ehdr;
using ElfW_Shdr = Elf64_Shdr;
using ElfW_Sym = Elf64_Sym;
using ElfW_Phdr = Elf64_Phdr;
using ElfW_Dyn = Elf64_Dyn;
#else
using ElfW_Ehdr = Elf32_Ehdr;
using ElfW_Shdr = Elf32_Shdr;
using ElfW_Sym = Elf32_Sym;
using ElfW_Phdr = Elf32_Phdr;
using ElfW_Dyn = Elf32_Dyn;
#endif

namespace {

struct SymbolEntry {
    std::string name;
    uintptr_t addr;
    bool global;
};

// Symbols of one loaded module, read from its file the first time dlsym()
// cannot answer a lookup for it.
class ModuleSymbols {
public:
    // `soname` is matched against the file name of each loaded module's path.
    bool Attach(const char *soname) {
        struct Context {
            const char *soname;
            size_t length;
            uintptr_t load_bias;
            const char *path;
        } context{soname, strlen(soname), 0, nullptr};

        dl_iterate_phdr(
            [](dl_phdr_info *info, size_t, void *data) -> int {
                auto &ctx = *static_cast<Context *>(data);
                const char *name = info->dlpi_name;
                if (!name || !*name) return 0;  // the main executable
                const char *file = strrchr(name, '/');
                file = file ? file + 1 : name;
                if (strncmp(file, ctx.soname, ctx.length) != 0 || file[ctx.length]) return 0;
                ctx.load_bias = info->dlpi_addr;
                ctx.path = name;
                return 1;
            },
            &context);
        if (!context.path) return false;

        soname_ = soname;
        path_ = context.path;
        load_bias_ = context.load_bias;
        return true;
    }

    void AddFallbackPath(const char *path) { fallback_paths_.emplace_back(path); }

    void *Lookup(std::string_view name) {
        char buffer[kMaxNameLength];
        if (!Terminate(name, buffer)) return nullptr;
        std::lock_guard lock(mutex_);
        return LookupLocked(buffer);
    }

    void *LookupPrefix(std::string_view prefix) {
        char buffer[kMaxNameLength];
        if (!Terminate(prefix, buffer)) return nullptr;
        std::lock_guard lock(mutex_);

        if (void *addr = dlsym(RTLD_DEFAULT, buffer)) return addr;
        EnsureLoaded();
        for (const auto &symbol : symbols_) {
            if (symbol.name.compare(0, strlen(buffer), buffer) == 0) {
                return reinterpret_cast<void *>(symbol.addr);
            }
        }
        return nullptr;
    }

private:
    static constexpr size_t kMaxNameLength = 1024;

    static bool Terminate(std::string_view name, char (&buffer)[kMaxNameLength]) {
        if (name.empty() || name.size() >= sizeof(buffer)) return false;
        memcpy(buffer, name.data(), name.size());
        buffer[name.size()] = '\0';
        return true;
    }

    // "_ZN3art9ArtMethod6InvokeE..." -> "_ZN3art9ArtMethod6Invoke": the
    // nested-name part up to and including the method's own name.
    static bool MethodKey(const char *mangled, std::string &key) {
        if (strncmp(mangled, "_ZN", 3) != 0) return false;
        std::string_view rest(mangled + 3, strlen(mangled + 3));
        size_t pos = 0;
        size_t key_end = 0;
        while (pos < rest.size() && isdigit(static_cast<unsigned char>(rest[pos]))) {
            size_t digits = pos;
            while (pos < rest.size() && isdigit(static_cast<unsigned char>(rest[pos]))) pos++;
            size_t length = 0;
            for (size_t i = digits; i < pos; i++) {
                length = length * 10 + static_cast<size_t>(rest[i] - '0');
                if (length > rest.size()) return false;
            }
            if (length == 0 || pos + length > rest.size()) break;
            pos += length;
            key_end = pos;
        }
        if (key_end == 0) return false;
        key.assign(mangled, 3 + key_end);
        return true;
    }

    void *LookupLocked(const char *name) {
        if (void *addr = dlsym(RTLD_DEFAULT, name)) return addr;
        EnsureLoaded();

        if (auto it = by_name_.find(name); it != by_name_.end()) {
            return reinterpret_cast<void *>(it->second);
        }

        // Internal-linkage symbols carry a `.__uniq.<hash>` tag in .symtab.
        const size_t length = strlen(name);
        for (const auto &symbol : symbols_) {
            if (symbol.name.compare(0, length, name) == 0) {
                return reinterpret_cast<void *>(symbol.addr);
            }
        }

        // Same class::method under another signature: the parameters of some
        // libart functions change between Android releases. Only the name
        // path has to match, so a differently-named function is never picked.
        std::string key;
        if (!MethodKey(name, key)) return nullptr;
        const SymbolEntry *best = nullptr;
        for (const auto &symbol : symbols_) {
            if (symbol.name.compare(0, key.size(), key) != 0) continue;
            const char next = symbol.name[key.size()];
            if (next != 'E' && next != 'I') continue;  // end of name, or template arguments
            if (!best || symbol.name.size() < best->name.size()) best = &symbol;
        }
        if (best) {
            LOGW("ArtSymbolResolver: '%s' not found, using '%s'", name, best->name.c_str());
            return reinterpret_cast<void *>(best->addr);
        }
        return nullptr;
    }

    void EnsureLoaded() {
        if (loaded_) return;
        loaded_ = true;

        if (!LoadFromFile(path_)) {
            for (const auto &path : fallback_paths_) {
                if (path != path_ && LoadFromFile(path)) break;
            }
        }
        for (const auto &symbol : symbols_) {
            auto [it, inserted] = by_name_.emplace(symbol.name, symbol.addr);
            if (!inserted && symbol.global) it->second = symbol.addr;
        }
        LOGI("ArtSymbolResolver: %zu symbols from %s", symbols_.size(), path_.c_str());
    }

    // Adds function/object symbols of one table. `table_base` is the load bias
    // the symbol values are relative to.
    void AddSymbols(const ElfW_Sym *syms, size_t count, const char *strtab, size_t strtab_size,
                    size_t table_base) {
        for (size_t i = 0; i < count; i++) {
            const ElfW_Sym &sym = syms[i];
            if (sym.st_value == 0 || sym.st_shndx == SHN_UNDEF) continue;
            if (sym.st_name >= strtab_size) continue;
            const uint8_t type = sym.st_info & 0xf;
            if (type != STT_FUNC && type != STT_OBJECT && type != STT_NOTYPE) continue;
            const char *name = strtab + sym.st_name;
            if (!name[0]) continue;
            symbols_.push_back({name, table_base + sym.st_value, (sym.st_info >> 4) != STB_LOCAL});        }
    }

    bool ParseSections(const uint8_t *file, size_t file_size, uint32_t type_wanted) {
        const auto *ehdr = reinterpret_cast<const ElfW_Ehdr *>(file);
        if (ehdr->e_shoff == 0 || ehdr->e_shnum == 0) return false;
        if (ehdr->e_shoff > file_size || ehdr->e_shnum > (file_size - ehdr->e_shoff) / sizeof(ElfW_Shdr)) {
            return false;
        }
        const auto *shdrs = reinterpret_cast<const ElfW_Shdr *>(file + ehdr->e_shoff);

        for (int i = 0; i < ehdr->e_shnum; i++) {
            const ElfW_Shdr &section = shdrs[i];
            if (section.sh_type != type_wanted || section.sh_link >= ehdr->e_shnum) continue;
            const ElfW_Shdr &strings = shdrs[section.sh_link];
            if (section.sh_entsize == 0) continue;
            if (section.sh_offset > file_size || section.sh_size > file_size - section.sh_offset) continue;
            if (strings.sh_offset > file_size || strings.sh_size > file_size - strings.sh_offset) continue;
            const auto *syms = reinterpret_cast<const ElfW_Sym *>(file + section.sh_offset);
            AddSymbols(syms, section.sh_size / section.sh_entsize, (const char *)file + strings.sh_offset,
                       strings.sh_size, load_bias_);
            return !symbols_.empty();
        }
        return false;
    }

    // Symbols of a mini-debuginfo ELF (from .gnu_debugdata) living in memory.
    bool ParseMiniDebuginfo(const uint8_t *data, size_t size) {
        const auto *ehdr = reinterpret_cast<const ElfW_Ehdr *>(data);
        if (size < sizeof(ElfW_Ehdr) || ehdr->e_shoff == 0 || ehdr->e_shnum == 0) return false;
        if (ehdr->e_shoff > size || ehdr->e_shnum > (size - ehdr->e_shoff) / sizeof(ElfW_Shdr)) {
            return false;
        }
        const auto *shdrs = reinterpret_cast<const ElfW_Shdr *>(data + ehdr->e_shoff);
        for (int i = 0; i < ehdr->e_shnum; i++) {
            const ElfW_Shdr &section = shdrs[i];
            if (section.sh_type != SHT_SYMTAB || section.sh_link >= ehdr->e_shnum) continue;
            const ElfW_Shdr &strings = shdrs[section.sh_link];
            if (section.sh_entsize == 0) continue;
            if (section.sh_offset > size || section.sh_size > size - section.sh_offset) continue;
            if (strings.sh_offset > size || strings.sh_size > size - strings.sh_offset) continue;
            const auto *syms = reinterpret_cast<const ElfW_Sym *>(data + section.sh_offset);
            AddSymbols(syms, section.sh_size / section.sh_entsize, (const char *)data + strings.sh_offset,
                       strings.sh_size, load_bias_);
            return !symbols_.empty();
        }
        return false;
    }

    // .gnu_debugdata is an XZ-compressed ELF holding the .symtab that was
    // stripped from the installed library (userdebug / GSI builds).
    bool ParseGnuDebugdata(const uint8_t *file, size_t file_size) {
        const auto *ehdr = reinterpret_cast<const ElfW_Ehdr *>(file);
        if (ehdr->e_shoff == 0 || ehdr->e_shnum == 0) return false;
        if (ehdr->e_shstrndx >= ehdr->e_shnum) return false;
        if (ehdr->e_shoff > file_size || ehdr->e_shnum > (file_size - ehdr->e_shoff) / sizeof(ElfW_Shdr)) {
            return false;
        }
        const auto *shdrs = reinterpret_cast<const ElfW_Shdr *>(file + ehdr->e_shoff);
        const ElfW_Shdr &names = shdrs[ehdr->e_shstrndx];
        if (names.sh_offset > file_size || names.sh_size > file_size - names.sh_offset) return false;
        const char *shstrtab = (const char *)file + names.sh_offset;

        const ElfW_Shdr *debugdata = nullptr;
        for (int i = 0; i < ehdr->e_shnum; i++) {
            if (shdrs[i].sh_name >= names.sh_size) continue;
            if (strcmp(shstrtab + shdrs[i].sh_name, ".gnu_debugdata") == 0) {
                debugdata = &shdrs[i];
                break;
            }
        }
        if (!debugdata) return false;
        if (debugdata->sh_offset > file_size || debugdata->sh_size > file_size - debugdata->sh_offset) {
            return false;
        }

        const uint8_t *xz = file + debugdata->sh_offset;
        const size_t decompressed_size = xz_decompress(xz, debugdata->sh_size, nullptr, 0);
        if (decompressed_size == 0) return false;

        std::vector<uint8_t> decompressed(decompressed_size);
        if (xz_decompress(xz, debugdata->sh_size, decompressed.data(), decompressed.size()) == 0) {
            return false;
        }
        if (decompressed.size() < SELFMAG || memcmp(decompressed.data(), ELFMAG, SELFMAG) != 0) {
            return false;
        }
        return ParseMiniDebuginfo(decompressed.data(), decompressed.size());
    }

    // .dynsym through PT_DYNAMIC, for libraries with the section header table removed.
    bool ParseDynamic(const uint8_t *file, size_t file_size) {
        const auto *ehdr = reinterpret_cast<const ElfW_Ehdr *>(file);
        if (ehdr->e_phoff > file_size || ehdr->e_phnum > (file_size - ehdr->e_phoff) / sizeof(ElfW_Phdr)) {
            return false;
        }
        const auto *phdrs = reinterpret_cast<const ElfW_Phdr *>(file + ehdr->e_phoff);

        const ElfW_Phdr *dynamic = nullptr;
        for (int i = 0; i < ehdr->e_phnum; i++) {
            if (phdrs[i].p_type == PT_DYNAMIC) {
                dynamic = &phdrs[i];
                break;
            }
        }
        if (!dynamic) return false;

        auto vaddr_to_offset = [&](uintptr_t vaddr) -> size_t {
            for (int i = 0; i < ehdr->e_phnum; i++) {
                const ElfW_Phdr &phdr = phdrs[i];
                if (phdr.p_type == PT_LOAD && vaddr >= phdr.p_vaddr && vaddr < phdr.p_vaddr + phdr.p_memsz) {
                    return static_cast<size_t>(phdr.p_offset + (vaddr - phdr.p_vaddr));
                }
            }
            return SIZE_MAX;
        };

        uintptr_t symtab = 0, strtab = 0, hash = 0, gnu_hash = 0, strtab_size = 0;
        if (dynamic->p_offset > file_size) return false;
        size_t entries = (file_size - dynamic->p_offset) / sizeof(ElfW_Dyn);
        if (entries == 0) return false;
        const auto *dyn = reinterpret_cast<const ElfW_Dyn *>(file + dynamic->p_offset);
        for (size_t i = 0; i < entries; i++) {
            if (dyn[i].d_tag == DT_NULL) break;
            switch (dyn[i].d_tag) {
                case DT_SYMTAB: symtab = dyn[i].d_un.d_ptr; break;
                case DT_STRTAB: strtab = dyn[i].d_un.d_ptr; break;
                case DT_STRSZ: strtab_size = dyn[i].d_un.d_val; break;
                case DT_HASH: hash = dyn[i].d_un.d_ptr; break;
                case DT_GNU_HASH: gnu_hash = dyn[i].d_un.d_ptr; break;
                default: break;
            }
        }
        if (!symtab || !strtab || !strtab_size) return false;

        const size_t symtab_offset = vaddr_to_offset(symtab);
        const size_t strtab_offset = vaddr_to_offset(strtab);
        if (symtab_offset == SIZE_MAX || strtab_offset == SIZE_MAX) return false;
        if (strtab_size > file_size - strtab_offset) return false;

        // The table has no explicit length; the hash tables record how many symbols it holds.
        size_t count = 0;
        if (hash) {
            const size_t hash_offset = vaddr_to_offset(hash);
            if (hash_offset == SIZE_MAX || hash_offset + 8 > file_size) return false;
            count = reinterpret_cast<const uint32_t *>(file + hash_offset)[1];  // nchain
        } else if (gnu_hash) {
            const size_t gnu_hash_offset = vaddr_to_offset(gnu_hash);
            if (gnu_hash_offset == SIZE_MAX || gnu_hash_offset + 16 > file_size) return false;
            const auto *table = reinterpret_cast<const uint32_t *>(file + gnu_hash_offset);
            const uint32_t nbuckets = table[0];
            const uint32_t sym_offset = table[1];
            const uint32_t bloom_size = table[2];
            const uint32_t bloom_words = bloom_size * (sizeof(void *) / 4);
            if (nbuckets == 0 || bloom_words == 0 || bloom_words > (file_size - gnu_hash_offset - 16) / 4) {
                return false;
            }
            const size_t buckets_offset = gnu_hash_offset + 16 + static_cast<size_t>(bloom_words) * 4;
            if (static_cast<size_t>(nbuckets) * 4 > file_size - buckets_offset) return false;
            const auto *buckets = reinterpret_cast<const uint32_t *>(file + buckets_offset);
            uint32_t highest = 0;
            for (uint32_t i = 0; i < nbuckets; i++) highest = std::max(highest, buckets[i]);
            if (highest < sym_offset) return false;
            const auto *chains = buckets + nbuckets;
            const size_t chains_available = (file_size - buckets_offset - static_cast<size_t>(nbuckets) * 4) / 4;
            for (size_t i = highest - sym_offset; i < chains_available; i++) {
                if (chains[i] & 1) {  // end of the chain
                    count = sym_offset + i + 1;
                    break;
                }
            }
        }
        if (count == 0) return false;
        if (symtab_offset > file_size || count > (file_size - symtab_offset) / sizeof(ElfW_Sym)) return false;

        AddSymbols(reinterpret_cast<const ElfW_Sym *>(file + symtab_offset), count,
                   (const char *)file + strtab_offset, strtab_size, load_bias_);
        return !symbols_.empty();
    }

    bool LoadFromFile(const std::string &path) {
        int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;

        struct stat st {};
        size_t file_size = 0;
        void *map = MAP_FAILED;
        bool ok = false;
        if (fstat(fd, &st) == 0 && st.st_size > static_cast<off_t>(sizeof(ElfW_Ehdr))) {
            file_size = static_cast<size_t>(st.st_size);
            map = mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
        }
        close(fd);
        if (map == MAP_FAILED) return false;

        const auto *file = static_cast<const uint8_t *>(map);
        const auto *ehdr = reinterpret_cast<const ElfW_Ehdr *>(file);
        const bool is_elf = memcmp(ehdr->e_ident, ELFMAG, SELFMAG) == 0 &&
                            ehdr->e_ident[EI_CLASS] == ELFCLASS64 && ehdr->e_ident[EI_DATA] == ELFDATA2LSB;

        if (is_elf) {
            // Preference order: full .symtab, mini-debuginfo, then the exported-only .dynsym.
            ok = ParseSections(file, file_size, SHT_SYMTAB) ||
                 ParseGnuDebugdata(file, file_size) ||
                 ParseSections(file, file_size, SHT_DYNSYM) ||
                 ParseDynamic(file, file_size);
        }
        munmap(map, file_size);
        return ok;
    }

    std::string soname_;
    std::string path_;
    std::vector<std::string> fallback_paths_;
    uintptr_t load_bias_ = 0;

    std::mutex mutex_;
    bool loaded_ = false;  // guarded by mutex_
    std::vector<SymbolEntry> symbols_;
    std::unordered_map<std::string, uintptr_t> by_name_;
};

ModuleSymbols &ArtSymbols() {
    static ModuleSymbols symbols;
    return symbols;
}

std::mutex &ModuleTablesMutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, ModuleSymbols> &ModuleTables() {
    static std::unordered_map<std::string, ModuleSymbols> tables;
    return tables;
}

}  // namespace

bool InitElfSymbolResolver() {
    ModuleSymbols &art = ArtSymbols();
    if (!art.Attach("libart.so")) return false;
    // On some builds the mapped path is not a plain file; keep the well-known
    // locations as backups.
    art.AddFallbackPath("/apex/com.android.art/debug/lib64/libart.so");
    art.AddFallbackPath("/apex/com.android.art/lib64/libart.so");
    art.AddFallbackPath("/system/lib64/libart.so");
    return true;
}

void *ArtSymbolResolver(std::string_view symbol_name) { return ArtSymbols().Lookup(symbol_name); }

void *ArtSymbolPrefixResolver(std::string_view symbol_prefix) {
    return ArtSymbols().LookupPrefix(symbol_prefix);
}

void *HookResolveSymbol(const char *module, const char *symbol) {
    if (!symbol || !symbol[0]) return nullptr;
    if (!module || !module[0]) return dlsym(RTLD_DEFAULT, symbol);

    std::lock_guard lock(ModuleTablesMutex());
    auto [it, inserted] = ModuleTables().try_emplace(module);
    if (inserted && !it->second.Attach(module)) {
        ModuleTables().erase(it);
        return nullptr;
    }
    return it->second.Lookup(symbol);
}
