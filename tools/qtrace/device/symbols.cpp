#include "symbols.h"

#include <elf.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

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
bool ReadSectionNames(int fd, uint64_t elf_off, const std::vector<Elf64_Shdr>& shdrs,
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
    return ReadAt(fd, &(*out)[0], out->size(), elf_off + sh.sh_offset);
}

uint16_t Rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t Rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool IsElf64At(int fd, uint64_t off, uint64_t file_size) {
    uint8_t magic[5] = {0};
    if (off > file_size || file_size - off < sizeof(magic)) return false;
    return ReadAt(fd, magic, sizeof(magic), off) &&
           std::memcmp(magic, ELFMAG, SELFMAG) == 0 && magic[4] == ELFCLASS64;
}

// An ELF stored uncompressed inside a ZIP container, as Android packs .so
// files into an APK: the linker maps them straight from the APK, so the
// module's name in /proc/self/maps is the APK and its mappings' file offsets
// are relative to the APK, not to the ELF. Returns the data offsets and sizes
// of every stored entry that starts with an ELF64 header.
std::vector<std::pair<uint64_t, uint64_t>> FindElvesInZip(const std::string& path,
                                                          uint64_t file_size) {
    std::vector<std::pair<uint64_t, uint64_t>> found;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return found;
    do {
        // End of central directory: a 22-byte record with a variable
        // comment, somewhere in the last 64 KiB + 22 bytes of the file.
        const uint64_t tail_len = std::min<uint64_t>(file_size, 65557);
        std::vector<uint8_t> tail(static_cast<size_t>(tail_len));
        if (!ReadAt(fd, tail.data(), tail.size(), file_size - tail_len)) break;
        ssize_t eocd = -1;
        for (ssize_t i = static_cast<ssize_t>(tail.size()) - 22; i >= 0; --i) {
            if (Rd32(&tail[i]) != 0x06054b50u) continue;
            const uint16_t comment = Rd16(&tail[i + 20]);
            if (static_cast<size_t>(i) + 22 + comment == tail.size()) {
                eocd = i;
                break;
            }
        }
        if (eocd < 0) break;
        const uint8_t* e = &tail[eocd];
        const uint64_t count = Rd16(e + 10);
        uint64_t cd_off = Rd32(e + 16);
        const uint64_t cd_size = Rd32(e + 12);
        if (cd_off == 0xffffffffu || cd_off + cd_size > file_size || count > 65535) break;
        std::vector<uint8_t> cd(static_cast<size_t>(cd_size));
        if (!ReadAt(fd, cd.data(), cd.size(), cd_off)) break;
        size_t p = 0;
        for (uint64_t n = 0; n < count && p + 46 <= cd.size(); ++n) {
            const uint8_t* c = &cd[p];
            if (Rd32(c) != 0x02014b50u) break;
            const uint16_t method = Rd16(c + 10);
            const uint32_t csize = Rd32(c + 20), usize = Rd32(c + 24);
            const uint16_t name_len = Rd16(c + 28), extra_len = Rd16(c + 30),
                           comment_len = Rd16(c + 32);
            const uint64_t local = Rd32(c + 42);
            p += 46u + name_len + extra_len + comment_len;
            if (method != 0 || csize != usize) continue;  // only stored entries are mapped
            uint8_t lh[30] = {0};
            if (local + sizeof(lh) > file_size ||
                !ReadAt(fd, lh, sizeof(lh), local) || Rd32(lh) != 0x04034b50u) {
                continue;
            }
            const uint64_t data = local + 30 + Rd16(lh + 26) + Rd16(lh + 28);
            if (usize != 0 && IsElf64At(fd, data, file_size)) {
                found.emplace_back(data, std::min<uint64_t>(usize, file_size - data));
            }
        }
    } while (false);
    ::close(fd);
    return found;
}

uint64_t FileSize(const std::string& path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 ? static_cast<uint64_t>(st.st_size) : 0;
}

// One PT_LOAD segment of an ELF: where it starts in the file and in memory.
struct LoadSeg {
    uint64_t offset = 0;
    uint64_t vaddr = 0;
    uint64_t filesz = 0;
    bool exec = false;
};

bool ReadLoadSegments(int fd, uint64_t elf_off, std::vector<LoadSeg>* out) {
    Elf64_Ehdr eh;
    if (!ReadAt(fd, &eh, sizeof(eh), elf_off) || eh.e_phentsize != sizeof(Elf64_Phdr) ||
        eh.e_phnum == 0 || eh.e_phnum > 128) {
        return false;
    }
    for (uint16_t i = 0; i < eh.e_phnum; i++) {
        Elf64_Phdr ph;
        if (!ReadAt(fd, &ph, sizeof(ph), elf_off + eh.e_phoff + i * eh.e_phentsize)) {
            return false;
        }
        if (ph.p_type == PT_LOAD && ph.p_filesz != 0) {
            out->push_back({ph.p_offset, ph.p_vaddr, ph.p_filesz,
                            (ph.p_flags & PF_X) != 0});
        }
    }
    return !out->empty();
}

// The virtual address page that the file offset `off` of an ELF is loaded at,
// or false when no PT_LOAD segment holds it (another file mapped from the
// container).
//
// Two segments can share a file page: with p_align 0x4000 and 4 KiB kernel
// pages, mmap rounds p_offset 0xc2c down to 0, and both the R segment at
// vaddr 0 and the RX segment at vaddr 0x4000 cover file offset 0. The
// mapping's permissions decide which one it is; picking the first segment
// would report the RX mapping's vaddr as 0 and shift the module base by one
// page (which in turn shifted every tracedb row offset).
bool VaddrOf(const std::vector<LoadSeg>& segs, uint64_t off, bool exec,
              uint64_t* vaddr) {
    const uint64_t page = static_cast<uint64_t>(getpagesize());
    const LoadSeg* best = nullptr;
    uint64_t best_page_off = 0;
    for (const LoadSeg& s : segs) {
        const uint64_t page_off = s.offset & ~(page - 1);
        if (off < page_off || off >= s.offset + s.filesz) continue;
        bool take = best == nullptr;
        if (!take) {
            const bool s_match = (s.exec == exec);
            const bool best_match = (best->exec == exec);
            take = s_match != best_match ? s_match : page_off > best_page_off;
        }
        if (take) {
            best = &s;
            best_page_off = page_off;
        }
    }
    if (best == nullptr) return false;
    *vaddr = (best->vaddr & ~(page - 1)) + (off - best_page_off);
    return true;
}

// One /proc/self/maps line of a file-backed mapping.
struct Range {
    uint64_t start = 0;
    uint64_t end = 0;
    uint64_t file_off = 0;
    bool exec = false;
};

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

// Loads STT_FUNC symbols from the ELF at `elf_off` inside the file behind fd,
// as ELF virtual addresses (the caller adds the load bias). `elf_off` is 0
// for a plain .so and the data offset of the entry for an ELF stored
// inside a container (an APK).
bool ReadFunctionSymbols(int fd, uint64_t elf_off,
                         std::vector<std::pair<uint64_t, std::string>>* out,
                         uint64_t* plt_start, uint64_t* plt_end) {
    Elf64_Ehdr eh;
    if (!ReadAt(fd, &eh, sizeof(eh), elf_off)) {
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
        if (!ReadAt(fd, &sh0, sizeof(sh0), elf_off + eh.e_shoff)) {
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
    if (!ReadAt(fd, shdrs.data(), shnum * sizeof(Elf64_Shdr), elf_off + eh.e_shoff)) {
        return false;
    }

    // The section-name string table is reached through e_shstrndx, possibly
    // with the SHN_XINDEX escape.
    size_t shstrndx = eh.e_shstrndx;
    if (shstrndx == SHN_XINDEX) {
        shstrndx = shdrs[0].sh_link;
    }
    std::string shstrtab;
    const bool have_names = ReadSectionNames(fd, elf_off, shdrs, shstrndx, &shstrtab);

    // Remember the PLT range: a call into a PLT stub is not a call into the
    // symbol that happens to precede it, so Lookup reports it as "plt".
    if (have_names) {
        for (size_t i = 0; i < shnum; ++i) {
            if (shdrs[i].sh_size == 0) continue;
            const std::string name = SectionName(shdrs, shstrtab, i);
            if (name != ".plt" && name != ".plt.sec" && name != ".plt.got") continue;
            const uint64_t start = shdrs[i].sh_addr;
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
        // A fully stripped image still is this module: it just has no
        // symbols to name addresses with.
        return true;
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
    if (!ReadAt(fd, strtab.data(), strtab.size(), elf_off + strsh.sh_offset)) {
        return false;
    }

    const size_t count = static_cast<size_t>(symsh.sh_size) / entsize;
    std::vector<char> symtab(count * entsize);
    if (!symtab.empty() &&
        !ReadAt(fd, symtab.data(), symtab.size(), elf_off + symsh.sh_offset)) {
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
        out->emplace_back(sym.st_value,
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
    std::map<std::string, std::vector<Range>> ranges;
    std::string line;
    while (std::getline(maps, line)) {
        unsigned long long start = 0;
        unsigned long long end = 0;
        unsigned long long file_off = 0;
        char perms[5] = {0};
        int consumed = 0;
        if (std::sscanf(line.c_str(), "%llx-%llx %4s %llx %*s %*s %n",
                        &start, &end, perms, &file_off, &consumed) != 4) {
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
        Range range;
        range.start = static_cast<uint64_t>(start);
        range.end = end_addr;
        range.file_off = static_cast<uint64_t>(file_off);
        range.exec = perms[2] == 'x';
        ranges[path].push_back(range);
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

    // Resolve each module's mappings to the ELF they belong to: a plain ELF
    // (elf_off 0) or one stored uncompressed in a container (an APK: the
    // linker maps the .so straight from it). Only mappings backed by one of
    // the ELF's PT_LOAD segments describe the module; anything else mapped
    // from the same file (the dex of that APK) is not this module's memory.
    for (auto& kv : by_path) {
        Module& m = kv.second;
        const auto it = ranges.find(kv.first);
        if (it == ranges.end()) continue;
        const uint64_t file_size = FileSize(kv.first);
        std::vector<LoadSeg> segs;
        int fd = -1;
        if (file_size != 0) fd = ::open(kv.first.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            if (IsElf64At(fd, 0, file_size)) {
                ReadLoadSegments(fd, 0, &segs);
            } else {
                // The executable pages tell which stored ELF is the mapped one.
                for (const auto& embedded : FindElvesInZip(kv.first, file_size)) {
                    std::vector<LoadSeg> candidate;
                    if (!ReadLoadSegments(fd, embedded.first, &candidate)) continue;
                    bool mapped = false;
                    for (const Range& r : it->second) {
                        uint64_t vaddr = 0;
                        if (r.exec && r.file_off >= embedded.first &&
                            VaddrOf(candidate, r.file_off - embedded.first, r.exec,
                                    &vaddr)) {
                            mapped = true;
                            break;
                        }
                    }
                    if (mapped) {
                        m.elf_off = embedded.first;
                        segs = candidate;
                        break;
                    }
                }
            }
            ::close(fd);
        }
        for (const Range& r : it->second) {
            Module::Map map;
            map.start = r.start;
            map.end = r.end;
            map.exec = r.exec;
            if (!segs.empty()) {
                uint64_t vaddr = 0;
                if (r.file_off < m.elf_off ||
                    !VaddrOf(segs, r.file_off - m.elf_off, r.exec, &vaddr)) {
                    continue;
                }
                map.vaddr = vaddr;
            } else {
                // Not an ELF we could parse: the loader's rule still gives
                // each mapping its own load address.
                map.vaddr = r.file_off;
            }
            m.maps.push_back(map);
        }
        if (m.maps.empty()) continue;
        // /proc/self/maps is sorted by address: the lowest mapping is the
        // instance BaseOf() reports.
        size_t first = 0;
        for (size_t i = 1; i < m.maps.size(); i++) {
            if (m.maps[i].start < m.maps[first].start) first = i;
        }
        const uint64_t base = m.maps[first].start - m.maps[first].vaddr;
        uint64_t end = 0;
        for (const Module::Map& map : m.maps) {
            if (map.start - map.vaddr == base) end = std::max(end, map.end);
        }
        m.base = base;
        m.end = end;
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
            m.elf_off = old[it->second].elf_off;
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
    // Symbol values are kept as ELF virtual addresses; Lookup adds the bias
    // of the particular load instance the address falls in.
    std::vector<std::pair<uint64_t, std::string>> syms;
    bool ok = ReadFunctionSymbols(fd, m->elf_off, &syms, &m->plt_start, &m->plt_end);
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
    const Module::Map* range = nullptr;
    auto pick = [&]() -> Module* {
        for (Module& cand : modules_) {
            const Module::Map* r = Cover(cand, addr);
            if (r == nullptr) continue;
            LoadModule(&cand);
            if (cand.elf_ok) {
                range = r;
                return &cand;
            }
        }
        return nullptr;
    };
    Module* m = pick();
    if (m == nullptr) {
        Refresh();
        m = pick();
    }
    if (m == nullptr || range == nullptr) {
        // Device nodes, JIT code caches and other non-ELF mappings must not
        // claim code addresses: better an unresolved address than a wrong one.
        return false;
    }

    *hit = SymHit{};
    hit->module = m->name;
    // The load bias of this instance of the module.
    const uint64_t bias = range->start - range->vaddr;
    const uint64_t off = addr - bias;
    hit->module_base = bias;
    hit->symbol_addr = bias;
    hit->offset = off;

    if (m->plt_start != 0 && off >= m->plt_start && off < m->plt_end) {
        hit->symbol = "plt";
        hit->symbol_addr = addr;
        hit->offset = 0;
        return true;
    }

    // Greatest symbol address <= addr.
    auto it = std::upper_bound(
        m->symbols.begin(), m->symbols.end(), off,
        [](uint64_t value, const std::pair<uint64_t, std::string>& sym) {
            return value < sym.first;
        });
    if (it != m->symbols.begin()) {
        --it;
        hit->symbol = it->second;
        hit->symbol_addr = bias + it->first;
        hit->offset = off - it->first;
    }
    return true;
}

const Symbolizer::Module::Map* Symbolizer::Cover(const Module& m, uint64_t addr) {
    for (const Module::Map& r : m.maps) {
        if (addr >= r.start && addr < r.end) return &r;
    }
    return nullptr;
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

void Symbolizer::FormatModule(uint64_t addr, char* out, size_t cap) {
    if (out == nullptr || cap == 0) {
        return;
    }
    auto find = [&](const std::string** name, uint64_t* bias) -> bool {
        for (const Module& m : modules_) {
            const Module::Map* r = Cover(m, addr);
            if (r != nullptr) {
                *name = &m.name;
                *bias = r->start - r->vaddr;
                return true;
            }
        }
        return false;
    };
    const std::string* name = nullptr;
    uint64_t bias = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (!find(&name, &bias)) {
            // Refresh takes the lock itself; drop it first.
        } else {
            std::snprintf(out, cap, "%s+0x%llx", name->c_str(),
                          static_cast<unsigned long long>(addr - bias));
            return;
        }
    }
    Refresh();
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (find(&name, &bias)) {
        std::snprintf(out, cap, "%s+0x%llx", name->c_str(),
                      static_cast<unsigned long long>(addr - bias));
        return;
    }
    std::snprintf(out, cap, "0x%llx", static_cast<unsigned long long>(addr));
}

}  // namespace qtrace
