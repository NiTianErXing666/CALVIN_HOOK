#pragma once

// Ptrace-based remote calls and ELF lookups inside another arm64 process.

#include <asm/ptrace.h>  // user_pt_regs
#include <elf.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>

namespace remote {

// Explains lookups on stdout.
void SetVerbose(bool on);

// True when the whole range was transferred.
bool Read(pid_t pid, uint64_t address, void *buffer, size_t size);
bool Write(pid_t pid, uint64_t address, const void *buffer, size_t size);

// Lowest mapping of the module whose file name equals `soname`; 0 when it is not loaded.
uint64_t ModuleBase(pid_t pid, const char *soname);

// The load base under which `probe` resolves to executable code. A file can be mapped more
// than once: system_server keeps a read-only copy of linker64 beside the loaded one, and a
// symbol resolved against that copy points into non-executable pages. Every mapping that
// starts at file offset 0 is tried; 0 when none fits.
uint64_t CodeBase(pid_t pid, const char *soname, const char *probe);

// True when `address` lies in a mapping with execute permission.
bool IsExecutable(pid_t pid, uint64_t address);

// Address of a dynamic symbol exported by the module at `base`; 0 when there is none.
uint64_t Symbol(pid_t pid, uint64_t base, const char *name);

// One stopped thread of the target that is made to run our calls.
class Thread {
public:
    explicit Thread(pid_t tid) : tid_(tid) {}
    ~Thread();
    Thread(const Thread &) = delete;
    Thread &operator=(const Thread &) = delete;

    // Stops the thread and remembers its registers.
    bool Attach(int timeout_ms);
    // Runs `function` with up to 8 integer arguments and waits for it to return.
    bool Call(uint64_t function, const uint64_t args[8], uint64_t &result, int timeout_ms);
    // Room above the call frame for data the callee reads (strings, structs).
    uint64_t Scratch(size_t size);
    // Puts the saved registers back and lets the thread continue.
    void Detach();

private:
    bool WaitReturn(int timeout_ms, uint64_t &result);
    bool GetRegs(user_pt_regs &regs);
    bool SetRegs(const user_pt_regs &regs);
    void Fail(const char *what) const;

    pid_t tid_;
    user_pt_regs saved_{};
    uint64_t call_sp_ = 0;
    uint64_t scratch_top_ = 0;
    uint64_t scratch_limit_ = 0;
    bool attached_ = false;
};

}  // namespace remote
