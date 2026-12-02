#include "elf_image.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>

namespace sohook {

namespace {

bool ReadWholeFile(const std::string &path, std::vector<uint8_t> *out, std::string *err) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        *err = "cannot open " + path + ": " + strerror(errno);
        return false;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        *err = "not a regular file: " + path;
        return false;
    }
    out->resize(static_cast<size_t>(st.st_size));
    size_t got = 0;
    while (got < out->size()) {
        ssize_t n = read(fd, out->data() + got, out->size() - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            *err = "read failed: " + path;
            return false;
        }
        if (n == 0) break;
        got += static_cast<size_t>(n);
    }
    close(fd);
    out->resize(got);
    return true;
}

bool WriteWholeFile(const std::string &path, const std::vector<uint8_t> &data, std::string *err) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        *err = "cannot create " + path + ": " + strerror(errno);
        return false;
    }
    size_t done = 0;
    while (done < data.size()) {
        ssize_t n = write(fd, data.data() + done, data.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            *err = "write failed: " + path;
            return false;
        }
        done += static_cast<size_t>(n);
    }
    close(fd);
    return true;
}

bool RangeInFile(uint64_t off, uint64_t size, size_t file_size) {
    return off <= file_size && size <= file_size - off;
}

}  // namespace

bool ElfFile::Load(const std::string &p, std::string *err) {
    path = p;
    return ReadWholeFile(p, &data, err);
}

bool ElfFile::Save(const std::string &p, std::string *err) const {
    return WriteWholeFile(p, data, err);
}

bool ElfFile::Parse(std::string *err) {
    if (data.size() < sizeof(Elf64_Ehdr)) {
        *err = "file is smaller than an ELF header";
        return false;
    }
    std::memcpy(&eh, data.data(), sizeof(eh));
    if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0) {
        *err = "bad ELF magic";
        return false;
    }
    if (eh.e_ident[EI_CLASS] != ELFCLASS64) {
        *err = "not a 64-bit ELF";
        return false;
    }
    if (eh.e_ident[EI_DATA] != ELFDATA2LSB) {
        *err = "not little-endian";
        return false;
    }
    if (eh.e_type != ET_DYN) {
        *err = "not a shared object (ET_DYN)";
        return false;
    }
    if (eh.e_machine != EM_AARCH64) {
        *err = "not an AArch64 ELF";
        return false;
    }
    if (eh.e_version != EV_CURRENT) {
        *err = "bad ELF version";
        return false;
    }
    if (eh.e_phentsize != sizeof(Elf64_Phdr) || eh.e_shentsize != sizeof(Elf64_Shdr)) {
        *err = "unsupported phdr/shdr entry size";
        return false;
    }
    if (eh.e_phnum == 0 || eh.e_phnum == PN_XNUM) {
        *err = "invalid e_phnum";
        return false;
    }
    if (eh.e_shnum == 0 || eh.e_shnum == SHN_UNDEF) {
        *err = "no section headers (bionic refuses to load this)";
        return false;
    }
    if (!RangeInFile(eh.e_phoff, static_cast<uint64_t>(eh.e_phnum) * sizeof(Elf64_Phdr),
                     data.size())) {
        *err = "program header table is outside the file";
        return false;
    }
    if (!RangeInFile(eh.e_shoff, static_cast<uint64_t>(eh.e_shnum) * sizeof(Elf64_Shdr),
                     data.size())) {
        *err = "section header table is outside the file";
        return false;
    }
    if ((eh.e_phoff % alignof(Elf64_Phdr)) != 0 || (eh.e_shoff % alignof(Elf64_Shdr)) != 0) {
        *err = "phdr/shdr table is not aligned";
        return false;
    }

    phdrs.resize(eh.e_phnum);
    std::memcpy(phdrs.data(), data.data() + eh.e_phoff, phdrs.size() * sizeof(Elf64_Phdr));

    sections.resize(eh.e_shnum);
    std::vector<Elf64_Shdr> shdrs(eh.e_shnum);
    std::memcpy(shdrs.data(), data.data() + eh.e_shoff, shdrs.size() * sizeof(Elf64_Shdr));

    if (eh.e_shstrndx >= sections.size()) {
        *err = "e_shstrndx is out of range";
        return false;
    }
    const Elf64_Shdr &strhdr = shdrs[eh.e_shstrndx];
    if (strhdr.sh_type != SHT_STRTAB ||
        !RangeInFile(strhdr.sh_offset, strhdr.sh_size, data.size())) {
        *err = "section name string table is invalid";
        return false;
    }
    const char *shstr = reinterpret_cast<const char *>(data.data()) + strhdr.sh_offset;
    const size_t shstr_size = strhdr.sh_size;

    for (size_t i = 0; i < sections.size(); i++) {
        Section &sec = sections[i];
        sec.sh = shdrs[i];
        if (sec.sh.sh_name < shstr_size) {
            const char *at = shstr + sec.sh.sh_name;
            sec.name.assign(at, strnlen(at, shstr_size - sec.sh.sh_name));
        }
        if (sec.sh.sh_type != SHT_NOBITS && sec.sh.sh_size > 0) {
            if (!RangeInFile(sec.sh.sh_offset, sec.sh.sh_size, data.size())) {
                *err = "section " + sec.name + " is outside the file";
                return false;
            }
            sec.bytes.assign(data.begin() + static_cast<ptrdiff_t>(sec.sh.sh_offset),
                             data.begin() + static_cast<ptrdiff_t>(sec.sh.sh_offset + sec.sh.sh_size));
        }
    }

    for (const Elf64_Phdr &ph : phdrs) {
        if (ph.p_type != PT_LOAD) continue;
        if (ph.p_filesz > ph.p_memsz) {
            *err = "PT_LOAD with p_filesz > p_memsz";
            return false;
        }
        if (!RangeInFile(ph.p_offset, ph.p_filesz, data.size())) {
            *err = "PT_LOAD extends past the end of the file";
            return false;
        }
        if ((ph.p_flags & PF_W) && (ph.p_flags & PF_X)) {
            *err = "PT_LOAD is both writable and executable";
            return false;
        }
    }
    if (!FindPhdr(PT_LOAD)) {
        *err = "no PT_LOAD segments";
        return false;
    }

    // bionic requires the .dynamic section header and PT_DYNAMIC to agree.
    const Section *dyn = FindSection(SHT_DYNAMIC);
    const Elf64_Phdr *pt_dyn = FindPhdr(PT_DYNAMIC);
    if (!dyn || !pt_dyn) {
        *err = "missing SHT_DYNAMIC or PT_DYNAMIC";
        return false;
    }
    if (dyn->sh.sh_offset != pt_dyn->p_offset || dyn->sh.sh_size != pt_dyn->p_filesz) {
        *err = ".dynamic section header does not match PT_DYNAMIC";
        return false;
    }
    return true;
}

const Elf64_Phdr *ElfFile::FindPhdr(uint32_t type) const {
    for (const Elf64_Phdr &ph : phdrs) {
        if (ph.p_type == type) return &ph;
    }
    return nullptr;
}

const Section *ElfFile::FindSection(uint32_t type) const {
    for (const Section &sec : sections) {
        if (sec.sh.sh_type == type) return &sec;
    }
    return nullptr;
}

const Section *ElfFile::FindSectionByName(const std::string &name) const {
    for (const Section &sec : sections) {
        if (sec.name == name) return &sec;
    }
    return nullptr;
}

const Elf64_Phdr *ElfFile::LoadContaining(uint64_t vaddr) const {
    for (const Elf64_Phdr &ph : phdrs) {
        if (ph.p_type != PT_LOAD) continue;
        if (vaddr >= ph.p_vaddr && vaddr < ph.p_vaddr + ph.p_filesz) return &ph;
    }
    return nullptr;
}

bool ElfFile::VaddrToOffset(uint64_t vaddr, uint64_t *off) const {
    const Elf64_Phdr *ph = LoadContaining(vaddr);
    if (!ph) return false;
    *off = ph->p_offset + (vaddr - ph->p_vaddr);
    return true;
}

bool ElfFile::OffsetToVaddr(uint64_t off, uint64_t *vaddr) const {
    for (const Elf64_Phdr &ph : phdrs) {
        if (ph.p_type != PT_LOAD) continue;
        if (off >= ph.p_offset && off < ph.p_offset + ph.p_filesz) {
            *vaddr = ph.p_vaddr + (off - ph.p_offset);
            return true;
        }
    }
    return false;
}

bool ElfFile::ReadAt(uint64_t off, void *out, size_t size) const {
    if (!RangeInFile(off, size, data.size())) return false;
    std::memcpy(out, data.data() + off, size);
    return true;
}

bool ElfFile::ReadVaddr(uint64_t vaddr, void *out, size_t size) const {
    uint64_t off = 0;
    if (!VaddrToOffset(vaddr, &off)) return false;
    return ReadAt(off, out, size);
}

std::vector<Elf64_Dyn> ElfFile::DynamicEntries() const {
    std::vector<Elf64_Dyn> out;
    const Section *dyn = FindSection(SHT_DYNAMIC);
    if (!dyn) return out;
    const size_t n = dyn->bytes.size() / sizeof(Elf64_Dyn);
    out.reserve(n);
    for (size_t i = 0; i < n; i++) {
        Elf64_Dyn d{};
        std::memcpy(&d, dyn->bytes.data() + i * sizeof(Elf64_Dyn), sizeof(d));
        out.push_back(d);
        if (d.d_tag == DT_NULL) break;
    }
    return out;
}

std::vector<Symbol> ElfFile::Symbols(const Section &symtab) const {
    std::vector<Symbol> out;
    if (symtab.sh.sh_type != SHT_SYMTAB && symtab.sh.sh_type != SHT_DYNSYM) return out;
    if (symtab.sh.sh_link >= sections.size()) return out;
    const Section &str = sections[symtab.sh.sh_link];
    if (str.sh.sh_type != SHT_STRTAB) return out;
    const size_t n = symtab.bytes.size() / sizeof(Elf64_Sym);
    out.reserve(n);
    for (size_t i = 0; i < n; i++) {
        Elf64_Sym s{};
        std::memcpy(&s, symtab.bytes.data() + i * sizeof(Elf64_Sym), sizeof(s));
        if (s.st_shndx == SHN_UNDEF) continue;
        Symbol sym;
        if (s.st_name < str.bytes.size()) {
            const char *base = reinterpret_cast<const char *>(str.bytes.data()) + s.st_name;
            sym.name.assign(base, strnlen(base, str.bytes.size() - s.st_name));
        }
        sym.value = s.st_value;
        sym.size = s.st_size;
        sym.info = s.st_info;
        sym.shndx = s.st_shndx;
        out.push_back(sym);
    }
    return out;
}

bool ElfFile::FindSymbol(const std::string &name, Symbol *out) const {
    // .symtab first: it also carries local functions. .dynsym is the fallback
    // for stripped-but-exported symbols.
    for (uint32_t type : {SHT_SYMTAB, SHT_DYNSYM}) {
        for (const Section &sec : sections) {
            if (sec.sh.sh_type != type) continue;
            for (const Symbol &sym : Symbols(sec)) {
                if (sym.name != name) continue;
                if (ELF64_ST_TYPE(sym.info) == STT_FUNC) {
                    *out = sym;
                    return true;
                }
            }
        }
    }
    for (const Section &sec : sections) {
        if (sec.sh.sh_type != SHT_SYMTAB && sec.sh.sh_type != SHT_DYNSYM) continue;
        for (const Symbol &sym : Symbols(sec)) {
            if (sym.name == name) {
                *out = sym;
                return true;
            }
        }
    }
    return false;
}

void ElfFile::FlushSectionHeaders() {
    for (size_t i = 0; i < sections.size(); i++) {
        std::memcpy(data.data() + eh.e_shoff + i * sizeof(Elf64_Shdr), &sections[i].sh,
                    sizeof(Elf64_Shdr));
    }
}

}  // namespace sohook
