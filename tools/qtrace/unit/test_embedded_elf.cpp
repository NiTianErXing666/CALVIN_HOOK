// Host-side unit test for qtrace::Symbolizer on an ELF inside a ZIP container
// (a .so stored in an APK and mapped by the linker straight from the APK).
//
//     test_embedded_elf <lib.so> <container.zip>
//
// Packs lib.so uncompressed at file offset 0x4000, maps it the way a loader
// would, and checks that addresses resolve to the container's name with the
// ELF's load bias, the ELF's symbols and its PLT range.

#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "symbols.h"

namespace {

int g_failures = 0;

void Check(bool cond, const char* what) {
    std::printf("%s %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++g_failures;
}

void Put16(std::vector<uint8_t>* v, uint16_t x) {
    v->push_back(static_cast<uint8_t>(x));
    v->push_back(static_cast<uint8_t>(x >> 8));
}

void Put32(std::vector<uint8_t>* v, uint32_t x) {
    for (int i = 0; i < 4; i++) v->push_back(static_cast<uint8_t>(x >> (8 * i)));
}

bool ReadFile(const char* path, std::vector<uint8_t>* out) {
    FILE* f = std::fopen(path, "rb");
    if (f == nullptr) return false;
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) != 0) out->insert(out->end(), buf, buf + n);
    std::fclose(f);
    return true;
}

constexpr uint64_t kElfOff = 0x4000;

// Returns the file offset where the entry's data starts.
uint64_t AppendLocal(std::vector<uint8_t>* zip, const std::string& name, uint64_t data_off,
                     const std::vector<uint8_t>& data) {
    const uint64_t local = zip->size();
    Put32(zip, 0x04034b50);
    Put16(zip, 20);     // version needed
    Put16(zip, 0);      // flags
    Put16(zip, 0);      // method: stored
    Put16(zip, 0);      // time
    Put16(zip, 0);      // date
    Put32(zip, 0);      // crc (not checked by the parser)
    Put32(zip, static_cast<uint32_t>(data.size()));
    Put32(zip, static_cast<uint32_t>(data.size()));
    Put16(zip, static_cast<uint16_t>(name.size()));
    const size_t extra_at = zip->size();
    Put16(zip, 0);      // extra length, patched below
    zip->insert(zip->end(), name.begin(), name.end());
    if (data_off != 0) {
        const uint64_t extra = data_off - zip->size();
        (*zip)[extra_at] = static_cast<uint8_t>(extra);
        (*zip)[extra_at + 1] = static_cast<uint8_t>(extra >> 8);
        zip->resize(static_cast<size_t>(data_off), 0);
    }
    zip->insert(zip->end(), data.begin(), data.end());
    return local;
}

void AppendCentral(std::vector<uint8_t>* zip, const std::string& name, uint64_t data_off,
                   uint64_t local_off, uint64_t size) {
    Put32(zip, 0x02014b50);
    Put16(zip, 20);     // version made by
    Put16(zip, 20);     // version needed
    Put16(zip, 0);      // flags
    Put16(zip, 0);      // method
    Put16(zip, 0);      // time
    Put16(zip, 0);      // date
    Put32(zip, 0);      // crc
    Put32(zip, static_cast<uint32_t>(size));
    Put32(zip, static_cast<uint32_t>(size));
    Put16(zip, static_cast<uint16_t>(name.size()));
    Put16(zip, 0);      // extra
    Put16(zip, 0);      // comment
    Put16(zip, 0);      // disk
    Put16(zip, 0);      // internal attrs
    Put32(zip, 0);      // external attrs
    Put32(zip, static_cast<uint32_t>(local_off));
    zip->insert(zip->end(), name.begin(), name.end());
    (void)data_off;
}

struct ElfInfo {
    uint64_t sym_value = 0;
    uint64_t plt_addr = 0;
    uint64_t plt_size = 0;
};

ElfInfo InspectElf(const std::vector<uint8_t>& elf) {
    ElfInfo info;
    const Elf64_Ehdr* eh = reinterpret_cast<const Elf64_Ehdr*>(elf.data());
    const Elf64_Shdr* sh = reinterpret_cast<const Elf64_Shdr*>(elf.data() + eh->e_shoff);
    const char* names = reinterpret_cast<const char*>(elf.data() + sh[eh->e_shstrndx].sh_offset);
    const Elf64_Shdr* dynsym = nullptr;
    const char* dynstr = nullptr;
    for (int i = 0; i < eh->e_shnum; i++) {
        const char* nm = names + sh[i].sh_name;
        if (std::strcmp(nm, ".plt") == 0) {
            info.plt_addr = sh[i].sh_addr;
            info.plt_size = sh[i].sh_size;
        }
        if (sh[i].sh_type == SHT_DYNSYM) {
            dynsym = &sh[i];
            dynstr = reinterpret_cast<const char*>(elf.data() + sh[sh[i].sh_link].sh_offset);
        }
    }
    if (dynsym != nullptr) {
        const size_t count = dynsym->sh_size / sizeof(Elf64_Sym);
        for (size_t i = 0; i < count; i++) {
            const Elf64_Sym* s = reinterpret_cast<const Elf64_Sym*>(elf.data() + dynsym->sh_offset) + i;
            if (std::strcmp(dynstr + s->st_name, "kv_embedded_fn") == 0) {
                info.sym_value = s->st_value;
            }
        }
    }
    return info;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::printf("usage: %s <lib.so> <container.zip>\n", argv[0]);
        return 2;
    }
    std::vector<uint8_t> elf;
    if (!ReadFile(argv[1], &elf) || elf.size() < sizeof(Elf64_Ehdr)) {
        std::printf("FAIL cannot read %s\n", argv[1]);
        return 1;
    }
    const ElfInfo info = InspectElf(elf);

    std::vector<uint8_t> zip;
    const std::string lib_name = "lib/x86_64/libkvemb.so";
    const uint64_t lib_local = AppendLocal(&zip, lib_name, kElfOff, elf);
    const std::string dex_name = "classes.dex";
    const std::vector<uint8_t> dex = {'d', 'e', 'x', '\n', '0', '3', '5', '\0', 1, 2, 3, 4, 5, 6, 7, 8};
    // Like zipalign does for an APK: every stored file starts on a page.
    const uint64_t dex_off = (kElfOff + elf.size() + 4095) & ~4095ull;
    const uint64_t dex_local = AppendLocal(&zip, dex_name, dex_off, dex);
    const uint64_t cd = zip.size();
    AppendCentral(&zip, lib_name, kElfOff, lib_local, elf.size());
    AppendCentral(&zip, dex_name, 0, dex_local, dex.size());
    const uint64_t cd_size = zip.size() - cd;
    Put32(&zip, 0x06054b50);
    Put16(&zip, 0); Put16(&zip, 0);
    Put16(&zip, 2); Put16(&zip, 2);
    Put32(&zip, static_cast<uint32_t>(cd_size));
    Put32(&zip, static_cast<uint32_t>(cd));
    Put16(&zip, 0);

    FILE* f = std::fopen(argv[2], "wb");
    if (f == nullptr) {
        std::printf("FAIL cannot write %s\n", argv[2]);
        return 1;
    }
    std::fwrite(zip.data(), 1, zip.size(), f);
    std::fclose(f);

    // Map the ELF the way a loader does: one read-only page for the headers,
    // then the rest executable. Offsets are into the container.
    int fd = ::open(argv[2], O_RDONLY);
    const size_t page = 4096;
    // Reserve a contiguous range first so the second segment can sit right
    // after the header page, as the loader places it. A fixed low address
    // keeps the order of the two loads below predictable.
    const size_t total = (elf.size() + page - 1) & ~(page - 1);
    void* reserve = ::mmap(reinterpret_cast<void*>(0x400000000000ull), total, PROT_NONE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (reserve == MAP_FAILED) {
        reserve = ::mmap(nullptr, total, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    }
    ::munmap(reserve, total);
    void* head = ::mmap(reserve, page, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd,
                        static_cast<off_t>(kElfOff));
    const size_t rest = ((elf.size() + page - 1) & ~(page - 1)) - page;
    // Segment 2 sits at ELF vaddr 0x1000, i.e. right after the header page.
    void* body = ::mmap(static_cast<char*>(head) + page, rest, PROT_READ | PROT_EXEC,
                        MAP_PRIVATE | MAP_FIXED, fd, static_cast<off_t>(kElfOff + page));
    // A second mapping of the same container that is not the ELF (the dex).
    void* dex_map = ::mmap(nullptr, page, PROT_READ, MAP_PRIVATE, fd,
                           static_cast<off_t>(dex_off));
    // The same container loaded a second time, far away from the first
    // instance: one .so mapped by two linker namespaces at unrelated addresses.
    const uint64_t kFarBase = 0x700000000000ull;
    void* far = ::mmap(reinterpret_cast<void*>(kFarBase), total, PROT_NONE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    const bool far_ok = far != MAP_FAILED;
    if (far_ok) {
        void* h2 = ::mmap(far, page, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd,
                          static_cast<off_t>(kElfOff));
        void* b2 = ::mmap(static_cast<char*>(far) + page, rest, PROT_READ | PROT_EXEC,
                          MAP_PRIVATE | MAP_FIXED, fd, static_cast<off_t>(kElfOff + page));
        if (h2 == MAP_FAILED || b2 == MAP_FAILED) {
            ::munmap(far, total);
            far = MAP_FAILED;
        }
    }
    ::close(fd);
    const bool mapped = head != MAP_FAILED && body != MAP_FAILED && dex_map != MAP_FAILED;
    Check(mapped, "mmap the ELF and the dex out of the container");
    if (!mapped) return 1;
    const uint64_t base = reinterpret_cast<uint64_t>(head);
    const uint64_t fn = base + info.sym_value;

    if (getenv("KV_DEBUG")) {
        FILE* mf = std::fopen("/proc/self/maps", "r");
        char line[512];
        while (std::fgets(line, sizeof(line), mf) != nullptr) {
            if (std::strstr(line, "kv-container") != nullptr) std::printf("  map %s", line);
        }
        std::fclose(mf);
        const Elf64_Ehdr* eh = reinterpret_cast<const Elf64_Ehdr*>(elf.data());
        for (int i = 0; i < eh->e_phnum; i++) {
            const Elf64_Phdr* ph = reinterpret_cast<const Elf64_Phdr*>(elf.data() + eh->e_phoff + i * eh->e_phentsize);
            std::printf("  phdr type %u off %#lx vaddr %#lx filesz %#lx\n", ph->p_type,
                        (unsigned long)ph->p_offset, (unsigned long)ph->p_vaddr, (unsigned long)ph->p_filesz);
        }
    }
    qtrace::Symbolizer sym;
    qtrace::SymHit hit;
    const bool found = sym.Lookup(fn, &hit);
    Check(found, "Lookup(fn) finds the container");
    Check(found && hit.module == std::string("kv-container.zip"), "module is the container's name");
    Check(found && hit.module_base == base, "module_base is the ELF's load bias, not the container's");
    Check(found && hit.symbol == "kv_embedded_fn", "symbol comes from the embedded ELF");
    Check(found && hit.offset == 0, "offset inside the symbol is 0");
    std::printf("  module=%s base=0x%llx symbol=%s (expected base 0x%llx)\n",
                hit.module.c_str(), static_cast<unsigned long long>(hit.module_base),
                hit.symbol.c_str(), static_cast<unsigned long long>(base));

    uint64_t module_base = 0, module_end = 0;
    Check(sym.BaseOf("kv-container.zip", &module_base, &module_end) && module_base == base,
          "BaseOf() returns the ELF's load bias");
    Check(module_end == reinterpret_cast<uint64_t>(body) + rest,
          "module range covers the ELF's mappings");

    if (info.plt_addr != 0) {
        qtrace::SymHit plt;
        const bool in_plt = sym.Lookup(base + info.plt_addr + 16, &plt);
        Check(in_plt && plt.symbol == "plt", "PLT entries resolve to the module's PLT range");
    }

    qtrace::SymHit other;
    Check(!sym.Lookup(reinterpret_cast<uint64_t>(dex_map), &other),
          "the container's other mapping is not claimed as module code");

    if (far != MAP_FAILED) {
        qtrace::SymHit h2;
        const bool f2 = sym.Lookup(kFarBase + info.sym_value, &h2);
        Check(f2 && h2.module == std::string("kv-container.zip") && h2.module_base == kFarBase &&
                  h2.symbol == "kv_embedded_fn" && h2.offset == 0,
              "second load: addresses resolve with that instance's own bias");
        qtrace::SymHit h1;
        Check(sym.Lookup(fn, &h1) && h1.module_base == base,
              "first load still resolves with its own bias");
        qtrace::SymHit exe;
        const bool fe = sym.Lookup(reinterpret_cast<uint64_t>(&Check), &exe);
        Check(fe && exe.module != std::string("kv-container.zip"),
              "code lying between the two loads is not claimed by the container");
        std::printf("  between: %s\n", exe.module.c_str());
        qtrace::SymHit gap;
        Check(!sym.Lookup(kFarBase + total + 0x100000, &gap),
              "an unmapped address between the loads stays unresolved");
    } else {
        std::printf("SKIP second load (0x%llx not free)\n", (unsigned long long)kFarBase);
    }

    char buf[256];
    sym.Format(fn, buf, sizeof(buf));
    Check(std::strstr(buf, "kv-container.zip") != nullptr && std::strstr(buf, "kv_embedded_fn") != nullptr,
          "Format names the container and the symbol");
    std::printf("  Format: %s\n", buf);

    ::munmap(head, page);
    ::munmap(body, rest);
    ::munmap(dex_map, page);
    if (far != MAP_FAILED) ::munmap(far, total);
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
