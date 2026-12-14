#pragma once

#include <cstdint>
#include <cstddef>
#include <string>

namespace dgt {

struct Config {
    std::string mode = "capture";   // capture | probe | trace (trace reserved for M2)
    std::string dir = "/data/data/com.google.android.gms/files/dgtrace";
    std::string only = "both";      // init | ss | both
    bool bundle = true;             // dump Bundle keys/values
    bool ctx = true;                // dump ctx / slot table when verifiable
    bool swap = true;               // false = observe RegisterNatives only
    std::string trace_cfg;          // qtrace config for mode=trace (default: <dir>/qtrace.cfg)
};

bool ParseConfig(const char* arg, Config* out, std::string* err);

// TBI-aware read: heap pointers carry a top-byte tag (0xb400...).
bool SafeRead(uint64_t addr, void* out, size_t len);
bool SafeStr(uint64_t addr, char* out, size_t cap);

bool WriteFile(const std::string& path, const void* data, size_t n);
bool AppendLine(const std::string& path, const std::string& line);
bool EnsureDir(const std::string& path);

// [base, end) of the executable mapping that contains `addr`; empty path on failure.
bool MapRangeForAddr(uint64_t addr, uint64_t* base, uint64_t* end, std::string* path);

// Reads the module's .dynsym directly (bypasses hook_sdk's resolver, which
// stops at .gnu_debugdata for libart and never reaches .dynsym). Used for
// JNI_GetCreatedJavaVMs, which lives in libart/libnativehelper's dynsym.
void* ResolveDynsym(const char* module, const char* symbol);

uint64_t NowUs();
int Tid();

std::string JsonEscape(const std::string& in);
std::string Hex(uint64_t v);
std::string JHex(uint64_t v);

}  // namespace dgt
