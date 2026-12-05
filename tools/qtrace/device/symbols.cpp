#include "symbols.h"

#include <elf.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace qtrace {
namespace {

constexpr uint64_t kRefreshIntervalMs = 1000;

// Sanity caps so a corrupt or hostile ELF cannot make us allocate unbounded
// memory.
constexpr size_t kMaxSectionTable = 64u << 20;
constexpr size_t kMaxSymbolTable = 128u << 20;
constexpr size_t kMaxStringTable = 64u << 20;

uint64_t NowMs() {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return static_cast<uint64_t>(ts.tv_sec) * 1000u +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000u;
}

std::string Basename(const std::string& path) {
    size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) {
        return path;
    }
    return path.substr(slash + 1);
}

// Reads exactly len bytes at off; short reads are retried.
bool ReadAt(int fd, void* buf, size_t len, uint64_t off) {
    char* p = static_cast<char*>(buf);
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done,
                          static_cast<off_t>(off + done));
        if (n <= 0) {
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

// Reads the section-name table; returns false when it cannot be used.
bool ReadSectionNames(int fd, const std::vector<Elf64_Shdr>& shdrs,
                      size_t shstrndx, std::string* out) {
    if (shstrndx >= shdrs.size()) {
        return false;
    }
    const Elf64_Shdr& sh = shdrs[shstrndx];
    if (sh.sh_type != SHT_STRTAB || sh.sh_size == 0 ||
        sh.sh_size > kMaxStringTable) {
        return false;
    }
    out->resize(static_cast<size_t>(sh.sh_size));
    return ReadAt(fd, &(*out)[0], out->size(), sh.sh_offset);
}

std::string SectionName(const std::vector<Elf64_Shdr>& shdrs,
                        const std::string& shstrtab, size_t idx) {
    if (idx >= shdrs.size() || shstrtab.empty()) {
        return std::string();
    }
    uint64_t name_off = shdrs[idx].sh_name;
    if (name_off >= shstrtab.size()) {
        return std::string();
    }
    const char* begin = shstrtab.data() + name_off;
    const char* end = static_cast<const char*>(
        std::memchr(begin, '\0', shstrtab.size() - static_cast<size_t>(name_off)));
    if (end == nullptr) {
        return std::string();
    }
    return std::string(begin, static_cast<size_t>(end - begin));
}

// Loads STT_FUNC symbols from the file behind fd, adding base to each value.
bool ReadFunctionSymbols(int fd, uint64_t base,
                         std::vector<std::pair<uint64_t, std::string>>* out,
                         uint64_t* plt_start, uint64_t* plt_end) {
    Elf64_Ehdr eh;
    if (!ReadAt(fd, &eh, sizeof(eh), 0)) {
        return false;
    }
    if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
        eh.e_ident[EI_CLASS] != ELFCLASS64 ||
        eh.e_shentsize != sizeof(Elf64_Shdr)) {
        return false;
    }
    if (eh.e_shoff == 0) {
        return false;
    }

    // Section count; 0 means extended numbering with the real count in
    // section header 0.
    size_t shnum = eh.e_shnum;
    if (shnum == 0) {
        Elf64_Shdr sh0;
        if (!ReadAt(fd, &sh0, sizeof(sh0), eh.e_shoff)) {
            return false;
        }
        if (sh0.sh_size == 0 ||
            sh0.sh_size > kMaxSectionTable / sizeof(Elf64_Shdr)) {
            return false;
        }
        shnum = static_cast<size_t>(sh0.sh_size);
    }
    if (shnum > kMaxSectionTable / sizeof(Elf64_Shdr)) {
        return false;
    }

    std::vector<Elf64_Shdr> shdrs(shnum);
    if (!ReadAt(fd, shdrs.data(), shnum * sizeof(Elf64_Shdr), eh.e_shoff)) {
        return false;
    }

    // The section-name string table is reached through e_shstrndx, possibly
    // with the SHN_XINDEX escape.
    size_t shstrndx = eh.e_shstrndx;
    if (shstrndx == SHN_XINDEX) {
        shstrndx = shdrs[0].sh_link;
    }
    std::string shstrtab;
    const bool have_names = ReadSectionNames(fd, shdrs, shstrndx, &shstrtab);

    // Remember the PLT range: a call into a PLT stub is not a call into the
    // symbol that happens to precede it, so Lookup reports it as "plt".
    if (have_names) {
        for (size_t i = 0; i < shnum; ++i) {
            if (shdrs[i].sh_size == 0) continue;
            const std::string name = SectionName(shdrs, shstrtab, i);
            if (name != ".plt" && name != ".plt.sec" && name != ".plt.got") continue;
            const uint64_t start = base + shdrs[i].sh_addr;
            const uint64_t end = start + shdrs[i].sh_size;
            if (*plt_start == 0 || start < *plt_start) *plt_start = start;
            if (end > *plt_end) *plt_end = end;
        }
    }

    // Prefer the full .symtab; fall back to .dynsym. Names are used when
    // available, section types otherwise.
    size_t sym_idx = shnum;
    if (have_names) {
        for (size_t i = 0; i < shnum; ++i) {
            if (shdrs[i].sh_type == SHT_SYMTAB &&
                SectionName(shdrs, shstrtab, i) == ".symtab") {
                sym_idx = i;
                break;
            }
        }
    }
    if (sym_idx == shnum) {
        for (size_t i = 0; i < shnum; ++i) {
            if (shdrs[i].sh_type == SHT_SYMTAB) {
                sym_idx = i;
                break;
            }
        }
    }
    if (sym_idx == shnum) {
        for (size_t i = 0; i < shnum; ++i) {
            if (shdrs[i].sh_type == SHT_DYNSYM) {
                sym_idx = i;
                break;
            }
        }
    }
    if (sym_idx >= shnum) {
        return false;
    }

    const Elf64_Shdr& symsh = shdrs[sym_idx];
    size_t entsize = symsh.sh_entsize != 0 ? static_cast<size_t>(symsh.sh_entsize)
                                           : sizeof(Elf64_Sym);
    if (entsize < sizeof(Elf64_Sym) || symsh.sh_size == 0 ||
        symsh.sh_size > kMaxSymbolTable) {
        return false;
    }
    if (symsh.sh_link >= shnum) {
        return false;
    }
    const Elf64_Shdr& strsh = shdrs[symsh.sh_link];
    if (strsh.sh_type != SHT_STRTAB || strsh.sh_size == 0 ||
        strsh.sh_size > kMaxStringTable) {
        return false;
    }

    std::vector<char> strtab(static_cast<size_t>(strsh.sh_size));
    if (!ReadAt(fd, strtab.data(), strtab.size(), strsh.sh_offset)) {
        return false;
    }

    const size_t count = static_cast<size_t>(symsh.sh_size) / entsize;
    std::vector<char> symtab(count * entsize);
    if (!symtab.empty() &&
        !ReadAt(fd, symtab.data(), symtab.size(), symsh.sh_offset)) {
        return false;
    }

    out->reserve(out->size() + count / 8 + 1);
    for (size_t i = 0; i < count; ++i) {
        Elf64_Sym sym;
        std::memcpy(&sym, symtab.data() + i * entsize, sizeof(sym));
        if (ELF64_ST_TYPE(sym.st_info) != STT_FUNC) {
            continue;
        }
        if (sym.st_shndx == SHN_UNDEF) {
            continue;
        }
        if (sym.st_name == 0 || sym.st_name >= strtab.size()) {
            continue;
        }
        const char* begin = strtab.data() + sym.st_name;
        const char* end = static_cast<const char*>(std::memchr(
            begin, '\0', strtab.size() - static_cast<size_t>(sym.st_name)));
        if (end == nullptr || end == begin) {
            continue;
        }
        out->emplace_back(base + sym.st_value,
                          std::string(begin, static_cast<size_t>(end - begin)));
    }
    return true;
}

}  // namespace

void Symbolizer::Refresh() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    uint64_t now = NowMs();
    if (last_refresh_ms_ != 0 && now >= last_refresh_ms_ &&
        now - last_refresh_ms_ < kRefreshIntervalMs) {
        return;
    }
    // Keep 0 as "never refreshed".
    last_refresh_ms_ = now != 0 ? now : 1;

    std::ifstream maps("/proc/self/maps");
    if (!maps.is_open()) {
        return;
    }

    std::map<std::string, Module> by_path;
    std::string line;
    while (std::getline(maps, line)) {
        unsigned long long start = 0;
        unsigned long long end = 0;
        unsigned long long file_off = 0;
        int consumed = 0;
        if (std::sscanf(line.c_str(), "%llx-%llx %*s %llx %*s %*s %n",
                        &start, &end, &file_off, &consumed) != 3) {
            continue;
        }
        if (consumed <= 0 || static_cast<size_t>(consumed) > line.size()) {
            continue;
        }
        size_t pos = static_cast<size_t>(consumed);
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) {
            ++pos;
        }
        if (pos >= line.size()) {
            continue;  // anonymous mapping
        }
        if (line[pos] != '/') {
            continue;  // "[vdso]", "[stack]", "[anon:...]" and friends
        }
        std::string path = line.substr(pos);
        if (!path.empty() && path.back() == '\r') {
            path.pop_back();
        }
        if (path.empty()) {
            continue;
        }

        // For every mapping of a shared object, start - file_offset is the
        // load base; use the smallest one.
        uint64_t base = static_cast<uint64_t>(start) -
                        static_cast<uint64_t>(file_off);
        uint64_t end_addr = static_cast<uint64_t>(end);
        auto it = by_path.find(path);
        if (it == by_path.end()) {
            Module m;
            m.path = path;
            m.name = Basename(path);
            m.base = base;
            m.end = end_addr;
            by_path.emplace(path, std::move(m));
        } else {
            if (base < it->second.base) {
                it->second.base = base;
            }
            if (end_addr > it->second.end) {
                it->second.end = end_addr;
            }
        }
    }
    if (by_path.empty()) {
        return;
    }

    // Carry over symbol tables of modules that were already parsed.
    std::map<std::string, size_t> old_index;
    for (size_t i = 0; i < modules_.size(); ++i) {
        old_index[modules_[i].path] = i;
    }
    std::vector<Module> old = std::move(modules_);
    modules_.clear();
    modules_.reserve(by_path.size());
    for (auto& kv : by_path) {
        Module& m = kv.second;
        auto it = old_index.find(m.path);
        if (it != old_index.end()) {
            m.loaded = old[it->second].loaded;
            m.elf_ok = old[it->second].elf_ok;
            m.plt_start = old[it->second].plt_start;
            m.plt_end = old[it->second].plt_end;
            m.symbols = std::move(old[it->second].symbols);
        }
        modules_.push_back(std::move(m));
    }
}

void Symbolizer::LoadModule(Module* m) {
    if (m == nullptr || m->loaded) {
        return;
    }
    // Mark before parsing: a broken or unreadable module is not retried.
    m->loaded = true;

    int fd = ::open(m->path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return;
    }
    std::vector<std::pair<uint64_t, std::string>> syms;
    bool ok = ReadFunctionSymbols(fd, m->base, &syms, &m->plt_start, &m->plt_end);
    m->elf_ok = ok;
    ::close(fd);
    if (!ok) {
        return;
    }

    std::stable_sort(syms.begin(), syms.end(),
                     [](const std::pair<uint64_t, std::string>& a,
                        const std::pair<uint64_t, std::string>& b) {
                         return a.first < b.first;
                     });
    m->symbols.clear();
    m->symbols.reserve(syms.size());
    for (auto& s : syms) {
        if (!m->symbols.empty() && m->symbols.back().first == s.first) {
            continue;  // keep the first entry for an address
        }
        m->symbols.push_back(std::move(s));
    }
}

bool Symbolizer::BaseOf(const std::string& name, uint64_t* base, uint64_t* end) {
    if (base == nullptr || end == nullptr) return false;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto find = [&]() -> bool {
        for (const Module& m : modules_) {
            if (m.name == name) {
                *base = m.base;
                *end = m.end;
                return true;
            }
        }
        return false;
    };
    if (!find()) {
        Refresh();
        if (!find()) return false;
    }
    return true;
}

bool Symbolizer::Lookup(uint64_t addr, SymHit* hit) {
    if (hit == nullptr) {
        return false;
    }
    std::lock_guard<std::recursive_mutex> lock(mutex_);

    // Several mappings can cover one address (ART boot images overlap the jars
    // they came from). Prefer a module that actually parses as ELF.
    Module* m = nullptr;
    auto pick = [&]() -> Module* {
        for (Module& cand : modules_) {
            if (addr < cand.base || addr >= cand.end) continue;
            LoadModule(&cand);
            if (cand.elf_ok) return &cand;
        }
        return nullptr;
    };
    m = pick();
    if (m == nullptr) {
        Refresh();
        m = pick();
    }
    if (m == nullptr) {
        // Device nodes, JIT code caches and other non-ELF mappings must not
        // claim code addresses: better an unresolved address than a wrong one.
        return false;
    }

    *hit = SymHit{};
    hit->module = m->name;
    hit->module_base = m->base;
    hit->symbol_addr = m->base;
    hit->offset = addr - m->base;

    if (m->plt_start != 0 && addr >= m->plt_start && addr < m->plt_end) {
        hit->symbol = "plt";
        hit->symbol_addr = addr;
        hit->offset = 0;
        return true;
    }

    // Greatest symbol address <= addr.
    auto it = std::upper_bound(
        m->symbols.begin(), m->symbols.end(), addr,
        [](uint64_t value, const std::pair<uint64_t, std::string>& sym) {
            return value < sym.first;
        });
    if (it != m->symbols.begin()) {
        --it;
        hit->symbol = it->second;
        hit->symbol_addr = it->first;
        hit->offset = addr - it->first;
    }
    return true;
}

void Symbolizer::Format(uint64_t addr, char* out, size_t cap) {
    if (out == nullptr || cap == 0) {
        return;
    }
    SymHit hit;
    if (!Lookup(addr, &hit)) {
        std::snprintf(out, cap, "0x%llx",
                      static_cast<unsigned long long>(addr));
        return;
    }
    uint64_t module_off = addr - hit.module_base;
    if (hit.symbol.empty()) {
        std::snprintf(out, cap, "%s+0x%llx", hit.module.c_str(),
                      static_cast<unsigned long long>(module_off));
        return;
    }
    std::snprintf(out, cap, "%s+0x%llx %s+0x%llx", hit.module.c_str(),
                  static_cast<unsigned long long>(module_off),
                  hit.symbol.c_str(),
                  static_cast<unsigned long long>(hit.offset));
}

}  // namespace qtrace
