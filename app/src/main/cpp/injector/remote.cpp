#include "remote.h"

#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/ptrace.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace remote {

namespace {

bool MemTransfer(pid_t pid, uint64_t address, void *buffer, size_t size, bool writing) {
    if (size == 0) return true;
    iovec local{buffer, size};
    iovec remote{reinterpret_cast<void *>(address), size};
    ssize_t done = writing ? process_vm_writev(pid, &local, 1, &remote, 1, 0)
                           : process_vm_readv(pid, &local, 1, &remote, 1, 0);
    if (done == static_cast<ssize_t>(size)) return true;
    // /proc/<pid>/mem reaches what process_vm_readv refuses (e.g. a vma without VM_READ).
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/mem", pid);
    const int fd = open(path, writing ? O_WRONLY : O_RDONLY);
    if (fd < 0) return false;
    const ssize_t n = writing ? pwrite(fd, buffer, size, static_cast<off_t>(address))
                              : pread(fd, buffer, size, static_cast<off_t>(address));
    close(fd);
    return n == static_cast<ssize_t>(size);
}

bool g_verbose = false;

void V(const char *fmt, ...) {
    if (!g_verbose) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("[v] ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
}

uint64_t NowMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

// Number of dynamic symbols, from DT_HASH or by walking the last GNU hash chain.
size_t SymbolCount(pid_t pid, uint64_t hash, uint64_t gnu_hash) {
    if (hash) {
        uint32_t counts[2]{};
        if (Read(pid, hash, counts, sizeof counts)) return counts[1];
        return 0;
    }
    if (!gnu_hash) return 0;
    uint32_t header[4]{};
    if (!Read(pid, gnu_hash, header, sizeof header)) return 0;
    const uint32_t buckets = header[0];
    const uint32_t symbol_offset = header[1];
    const uint32_t bloom_words = header[2];
    std::vector<uint32_t> table(buckets);
    const uint64_t buckets_addr = gnu_hash + sizeof header + static_cast<uint64_t>(bloom_words) * 8;
    if (!Read(pid, buckets_addr, table.data(), buckets * sizeof(uint32_t))) return 0;
    uint32_t last = 0;
    for (const uint32_t bucket : table) last = std::max(last, bucket);
    if (last < symbol_offset) return 0;
    uint64_t chain_addr = buckets_addr + buckets * sizeof(uint32_t);
    for (;;) {
        uint32_t word = 0;
        if (!Read(pid, chain_addr + (last - symbol_offset) * sizeof(uint32_t), &word, sizeof word))
            return 0;
        if (word & 1) return last + 1;
        ++last;
    }
}

}  // namespace

bool Read(pid_t pid, uint64_t address, void *buffer, size_t size) {
    return MemTransfer(pid, address, buffer, size, false);
}

bool Write(pid_t pid, uint64_t address, const void *buffer, size_t size) {
    return MemTransfer(pid, address, const_cast<void *>(buffer), size, true);
}

uint64_t ModuleBase(pid_t pid, const char *soname) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/maps", pid);
    FILE *file = fopen(path, "r");
    if (!file) {
        V("cannot open %s", path);
        return 0;
    }
    char line[PATH_MAX];
    uint64_t base = 0;
    while (fgets(line, sizeof line, file)) {
        uint64_t start = 0;
        uint64_t end = 0;
        char perms[5]{};
        int name_offset = 0;
        if (sscanf(line, "%lx-%lx %4s %*x %*x:%*x %*u %n", &start, &end, perms, &name_offset) < 3)
            continue;
        char *name = line + name_offset;
        name[strcspn(name, "\n")] = '\0';
        const char *slash = strrchr(name, '/');
        const char *leaf = slash ? slash + 1 : name;
        if (strcmp(leaf, soname) == 0) {
            base = start;
            break;
        }
    }
    fclose(file);
    V("%s in pid %d: base 0x%llx", soname, pid, (unsigned long long)base);
    return base;
}

void SetVerbose(bool on) { g_verbose = on; }

uint64_t Symbol(pid_t pid, uint64_t base, const char *name) {
    Elf64_Ehdr ehdr{};
    if (!Read(pid, base, &ehdr, sizeof ehdr) || memcmp(ehdr.e_ident, ELFMAG, SELFMAG) != 0) {
        V("cannot read ELF header at 0x%llx", (unsigned long long)base);
        return 0;
    }
    std::vector<Elf64_Phdr> phdrs(ehdr.e_phnum);
    if (!Read(pid, base + ehdr.e_phoff, phdrs.data(), phdrs.size() * sizeof(Elf64_Phdr))) return 0;

    uint64_t dyn_vaddr = 0;
    uint64_t dyn_size = 0;
    for (const auto &phdr : phdrs) {
        if (phdr.p_type == PT_DYNAMIC) {
            dyn_vaddr = phdr.p_vaddr;
            dyn_size = phdr.p_memsz;
        }
    }
    if (!dyn_size || dyn_size > 1u << 20) return 0;
    std::vector<Elf64_Dyn> dyn(dyn_size / sizeof(Elf64_Dyn));
    if (!Read(pid, base + dyn_vaddr, dyn.data(), dyn.size() * sizeof(Elf64_Dyn))) return 0;

    // d_ptr values are either relative to the image or already relocated; tell them apart by range.
    const auto absolute = [&](uint64_t value) { return value < base ? base + value : value; };
    uint64_t symtab = 0;
    uint64_t strtab = 0;
    uint64_t strsz = 0;
    uint64_t hash = 0;
    uint64_t gnu_hash = 0;
    uint64_t syment = sizeof(Elf64_Sym);
    for (const auto &entry : dyn) {
        switch (entry.d_tag) {
            case DT_SYMTAB: symtab = absolute(entry.d_un.d_ptr); break;
            case DT_STRTAB: strtab = absolute(entry.d_un.d_ptr); break;
            case DT_STRSZ: strsz = entry.d_un.d_val; break;
            case DT_HASH: hash = absolute(entry.d_un.d_ptr); break;
            case DT_GNU_HASH: gnu_hash = absolute(entry.d_un.d_ptr); break;
            case DT_SYMENT: syment = entry.d_un.d_val; break;
            case DT_NULL: break;
            default: break;
        }
        if (entry.d_tag == DT_NULL) break;
    }
    if (!symtab || !strtab || !strsz || strsz > 16u << 20 || syment < sizeof(Elf64_Sym)) return 0;

    const size_t count = SymbolCount(pid, hash, gnu_hash);
    if (!count || count > (1u << 20)) return 0;
    std::vector<char> strings(strsz);
    if (!Read(pid, strtab, strings.data(), strsz)) {
        V("cannot read strtab");
        return 0;
    }

    constexpr size_t kChunk = 256;
    std::vector<Elf64_Sym> symbols(kChunk);
    for (size_t offset = 0; offset < count; offset += kChunk) {
        const size_t amount = std::min(kChunk, count - offset);
        if (!Read(pid, symtab + offset * syment, symbols.data(), amount * sizeof(Elf64_Sym))) {
            V("cannot read symtab chunk at %zu", offset);
            return 0;
        }
        for (size_t i = 0; i < amount; ++i) {
            const Elf64_Sym &sym = symbols[i];
            if (sym.st_shndx == SHN_UNDEF || sym.st_name >= strsz) continue;
            if (ELF64_ST_TYPE(sym.st_info) != STT_FUNC) continue;
            if (strcmp(strings.data() + sym.st_name, name) == 0) return base + sym.st_value;
        }
    }
    return 0;
}

Thread::~Thread() { Detach(); }

bool Thread::GetRegs(user_pt_regs &regs) {
    iovec io{&regs, sizeof regs};
    return ptrace(PTRACE_GETREGSET, tid_, reinterpret_cast<void *>(NT_PRSTATUS), &io) == 0;
}

bool Thread::SetRegs(const user_pt_regs &regs) {
    iovec io{const_cast<user_pt_regs *>(&regs), sizeof regs};
    return ptrace(PTRACE_SETREGSET, tid_, reinterpret_cast<void *>(NT_PRSTATUS), &io) == 0;
}

void Thread::Fail(const char *what) const {
    fprintf(stderr, "[-] tid %d: %s: %s\n", tid_, what, strerror(errno));
}

bool Thread::Attach(int timeout_ms) {
    if (attached_) return true;
    if (ptrace(PTRACE_ATTACH, tid_, 0, 0) != 0) {
        Fail("PTRACE_ATTACH");
        return false;
    }
    const uint64_t deadline = NowMs() + timeout_ms;
    for (;;) {
        int status = 0;
        const pid_t seen = waitpid(tid_, &status, __WALL | WNOHANG);
        if (seen == tid_) {
            if (!WIFSTOPPED(status)) {
                fprintf(stderr, "[-] tid %d: did not stop\n", tid_);
                return false;
            }
            break;
        }
        if (seen < 0 && errno != EINTR) {
            Fail("waitpid");
            return false;
        }
        if (NowMs() > deadline) {
            fprintf(stderr, "[-] tid %d: does not answer PTRACE_ATTACH (frozen in the background? "
                            "bring it to the front with -f)\n",
                    tid_);
            ptrace(PTRACE_DETACH, tid_, 0, 0);
            return false;
        }
        usleep(500);
    }
    if (!GetRegs(saved_)) {
        Fail("PTRACE_GETREGSET");
        ptrace(PTRACE_DETACH, tid_, 0, 0);
        return false;
    }
    // The callee builds its frames below call_sp_; our data sits above them, under the saved sp.
    call_sp_ = (saved_.sp - 8192) & ~uint64_t(0xf);
    scratch_top_ = saved_.sp - 16;
    scratch_limit_ = call_sp_ + 256;
    attached_ = true;
    return true;
}

bool Thread::WaitReturn(int timeout_ms, uint64_t &result) {
    const uint64_t deadline = NowMs() + timeout_ms;
    for (;;) {
        int status = 0;
        const pid_t seen = waitpid(tid_, &status, __WALL | WNOHANG);
        if (seen == tid_) {
            if (WIFEXITED(status) || WIFSIGNALED(status)) {
                fprintf(stderr, "[-] tid %d: exited during the remote call\n", tid_);
                attached_ = false;
                return false;
            }
            if (WIFSTOPPED(status)) {
                const int signal = WSTOPSIG(status);
                if (signal == SIGSEGV || signal == SIGBUS || signal == SIGILL) {
                    user_pt_regs regs{};
                    GetRegs(regs);
                    if (regs.pc == 0) {
                        result = regs.regs[0];
                        return true;
                    }
                    fprintf(stderr, "[-] tid %d: crashed inside the remote call (pc 0x%llx)\n", tid_,
                            static_cast<unsigned long long>(regs.pc));
                    return false;
                }
                // Stops caused by us are resumed silently; real signals keep going to the thread.
                const bool ours = signal == SIGTRAP || signal == SIGSTOP || signal == SIGTSTP ||
                                  signal == SIGTTIN || signal == SIGTTOU;
                if (ptrace(PTRACE_CONT, tid_, 0, ours ? 0 : signal) != 0) {
                    Fail("PTRACE_CONT");
                    return false;
                }
            }
            continue;
        }
        if (seen < 0 && errno != EINTR) {
            Fail("waitpid");
            return false;
        }
        if (NowMs() > deadline) {
            fprintf(stderr, "[-] tid %d: remote call did not return in %d ms\n", tid_, timeout_ms);
            return false;
        }
        usleep(500);
    }
}

bool Thread::Call(uint64_t function, const uint64_t args[8], uint64_t &result, int timeout_ms) {
    if (!attached_) return false;
    user_pt_regs regs = saved_;
    for (int i = 0; i < 8; ++i) regs.regs[i] = args[i];
    regs.sp = call_sp_;
    regs.pc = function;
    regs.regs[30] = 0;  // returning lands on the null page: our trap
    result = 0;
    bool ok = SetRegs(regs) && ptrace(PTRACE_CONT, tid_, 0, 0) == 0;
    if (ok) {
        ok = WaitReturn(timeout_ms, result);
    } else {
        Fail("start remote call");
    }
    // Back to where the thread was, whether or not the call worked, so the next one starts clean.
    if (attached_ && !SetRegs(saved_)) {
        Fail("PTRACE_SETREGSET");
        attached_ = false;
        ok = false;
    }
    return ok;
}

uint64_t Thread::Scratch(size_t size) {
    if (!attached_) return 0;
    const uint64_t address = (scratch_top_ - size) & ~uint64_t(0xf);
    if (address < scratch_limit_) {
        fprintf(stderr, "[-] tid %d: out of scratch space\n", tid_);
        return 0;
    }
    scratch_top_ = address;
    return address;
}

void Thread::Detach() {
    if (!attached_) return;
    SetRegs(saved_);
    if (ptrace(PTRACE_DETACH, tid_, 0, 0) != 0) Fail("PTRACE_DETACH");
    attached_ = false;
}

}  // namespace remote
