#include "util.h"

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#include <elf.h>
#include <link.h>
#include <sys/mman.h>

namespace dgt {

bool ParseConfig(const char* arg, Config* out, std::string* err) {
    if (arg == nullptr || *arg == '\0') return true;
    std::istringstream is(arg);
    std::string tok;
    while (is >> tok) {
        auto eq = tok.find('=');
        if (eq == std::string::npos) {
            if (err) *err = "token without '=': " + tok;
            return false;
        }
        std::string k = tok.substr(0, eq);
        std::string v = tok.substr(eq + 1);
        if (k == "mode") out->mode = v;
        else if (k == "dir") out->dir = v;
        else if (k == "only") out->only = v;
        else if (k == "bundle") out->bundle = (v != "0" && v != "false");
        else if (k == "ctx") out->ctx = (v != "0" && v != "false");
        else if (k == "swap") out->swap = (v != "0" && v != "false");
        else if (k == "trace_cfg") out->trace_cfg = v;
        // Unknown keys are ignored on purpose: one payload serves future modes.
    }
    return true;
}

bool SafeRead(uint64_t addr, void* out, size_t len) {
    addr &= 0x00FFFFFFFFFFFFFFULL;
    if (addr < 0x1000 || addr >= 0x0001000000000000ULL) return false;
    struct iovec local{out, len};
    struct iovec remote{reinterpret_cast<void*>(addr), len};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) ==
           static_cast<ssize_t>(len);
}

bool SafeStr(uint64_t addr, char* out, size_t cap) {
    if (cap < 2) return false;
    size_t i = 0;
    for (; i + 1 < cap; ++i) {
        char c = 0;
        if (!SafeRead(addr + i, &c, 1)) break;
        if (c == 0) break;
        out[i] = c;
    }
    if (i == 0) return false;
    out[i] = 0;
    return true;
}

bool WriteFile(const std::string& path, const void* data, size_t n) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    const char* p = static_cast<const char*>(data);
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, p + done, n - done);
        if (w <= 0) break;
        done += static_cast<size_t>(w);
    }
    close(fd);
    return done == n;
}

bool AppendLine(const std::string& path, const std::string& line) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) return false;
    std::string s = line;
    s.push_back('\n');
    ssize_t w = write(fd, s.data(), s.size());
    close(fd);
    return w == static_cast<ssize_t>(s.size());
}

bool EnsureDir(const std::string& path) {
    if (path.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        if (j > i) {
            cur += path.substr(i, j - i);
            if (mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) return false;
            cur += "/";
        }
        if (j == path.size()) break;
        i = j + 1;
    }
    return true;
}

bool MapRangeForAddr(uint64_t addr, uint64_t* base, uint64_t* end, std::string* path) {
    std::ifstream f("/proc/self/maps");
    std::string line;
    while (std::getline(f, line)) {
        unsigned long long lo = 0, hi = 0;
        char perms[8] = {0};
        char dev[16] = {0};
        unsigned long long off = 0;
        unsigned long inode = 0;
        int pos = 0;
        if (std::sscanf(line.c_str(), "%llx-%llx %7s %llx %15s %lu %n",
                        &lo, &hi, perms, &off, dev, &inode, &pos) < 6) {
            continue;
        }
        if (addr < lo || addr >= hi) continue;
        if (base) *base = lo;
        if (end) *end = hi;
        if (path) {
            std::string p = pos > 0 ? line.substr(static_cast<size_t>(pos)) : "";
            while (!p.empty() && p.front() == ' ') p.erase(p.begin());
            *path = p;
        }
        return true;
    }
    return false;
}

namespace {
struct ModCtx {
    const char* soname;
    size_t len;
    uint64_t bias;
    std::string path;
};

int ModCb(dl_phdr_info* info, size_t, void* data) {
    auto* c = static_cast<ModCtx*>(data);
    const char* name = info->dlpi_name;
    if (!name || !*name) return 0;
    const char* file = strrchr(name, '/');
    file = file ? file + 1 : name;
    if (strncmp(file, c->soname, c->len) != 0 || file[c->len]) return 0;
    c->bias = info->dlpi_addr;
    c->path = name;
    return 1;
}
}  // namespace

void* ResolveDynsym(const char* module, const char* symbol) {
    if (!module || !symbol) return nullptr;
    ModCtx ctx{module, strlen(module), 0, {}};
    dl_iterate_phdr(ModCb, &ctx);
    if (ctx.path.empty()) return nullptr;

    int fd = open(ctx.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    struct stat st {};
    if (fstat(fd, &st) != 0 || st.st_size <= static_cast<off_t>(sizeof(Elf64_Ehdr))) {
        close(fd);
        return nullptr;
    }
    const size_t size = static_cast<size_t>(st.st_size);
    void* map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return nullptr;
    const auto* base = static_cast<const uint8_t*>(map);
    const auto* eh = reinterpret_cast<const Elf64_Ehdr*>(base);
    void* out = nullptr;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) == 0 && eh->e_ident[EI_CLASS] == ELFCLASS64 &&
        eh->e_shoff != 0 && eh->e_shnum != 0 &&
        eh->e_shoff <= size && eh->e_shnum <= (size - eh->e_shoff) / sizeof(Elf64_Shdr)) {
        const auto* sh = reinterpret_cast<const Elf64_Shdr*>(base + eh->e_shoff);
        for (int i = 0; i < eh->e_shnum && !out; ++i) {
            if (sh[i].sh_type != SHT_DYNSYM || sh[i].sh_link >= eh->e_shnum) continue;
            if (sh[i].sh_entsize == 0 || sh[i].sh_offset > size ||
                sh[i].sh_size > size - sh[i].sh_offset) {
                continue;
            }
            const Elf64_Shdr& str = sh[sh[i].sh_link];
            if (str.sh_offset > size || str.sh_size > size - str.sh_offset) continue;
            const auto* syms = reinterpret_cast<const Elf64_Sym*>(base + sh[i].sh_offset);
            const char* strs = reinterpret_cast<const char*>(base + str.sh_offset);
            const size_t n = sh[i].sh_size / sh[i].sh_entsize;
            for (size_t k = 0; k < n; ++k) {
                const Elf64_Sym& s = syms[k];
                if (s.st_value == 0 || s.st_shndx == SHN_UNDEF) continue;
                if (s.st_name >= str.sh_size) continue;
                if (strcmp(strs + s.st_name, symbol) != 0) continue;
                out = reinterpret_cast<void*>(ctx.bias + s.st_value);
                break;
            }
        }
    }
    munmap(map, size);
    return out;
}

uint64_t NowUs() {
    struct timeval tv {};
    gettimeofday(&tv, nullptr);
    return static_cast<uint64_t>(tv.tv_sec) * 1000000ULL +
           static_cast<uint64_t>(tv.tv_usec);
}

int Tid() { return static_cast<int>(gettid()); }

std::string JsonEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

std::string JHex(uint64_t v) { return "\"" + Hex(v) + "\""; }

std::string Hex(uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

}  // namespace dgt
