#pragma once

#include <elf.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sohook {

struct Section {
    std::string name;
    Elf64_Shdr sh{};
    std::vector<uint8_t> bytes;  // empty for SHT_NOBITS
};

struct Symbol {
    std::string name;
    uint64_t value = 0;
    uint64_t size = 0;
    uint8_t info = 0;
    uint16_t shndx = 0;
};

// Minimal ELF64 reader/writer for ARM64 shared objects. Section headers stay
// where they are; the patcher only appends segments and rewrites a few fields.
class ElfFile {
public:
    bool Load(const std::string &path, std::string *err);
    bool Save(const std::string &path, std::string *err) const;
    bool Parse(std::string *err);

    const Elf64_Phdr *FindPhdr(uint32_t type) const;
    const Section *FindSection(uint32_t type) const;
    const Section *FindSectionByName(const std::string &name) const;

    // LOAD segment whose file-backed range contains `vaddr`.
    const Elf64_Phdr *LoadContaining(uint64_t vaddr) const;
    bool VaddrToOffset(uint64_t vaddr, uint64_t *off) const;
    bool OffsetToVaddr(uint64_t off, uint64_t *vaddr) const;
    bool ReadAt(uint64_t off, void *out, size_t size) const;
    bool ReadVaddr(uint64_t vaddr, void *out, size_t size) const;

    bool FindSymbol(const std::string &name, Symbol *out) const;
    std::vector<Symbol> Symbols(const Section &symtab) const;
    std::vector<Elf64_Dyn> DynamicEntries() const;

    // Write sections[i].sh back into `data` (for the .dynamic header update).
    void FlushSectionHeaders();

    std::vector<uint8_t> data;
    Elf64_Ehdr eh{};
    std::vector<Elf64_Phdr> phdrs;
    std::vector<Section> sections;
    std::string path;
};

}  // namespace sohook
