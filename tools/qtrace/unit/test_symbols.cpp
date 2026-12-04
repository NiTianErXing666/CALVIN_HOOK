// Host-side unit test for qtrace::Symbolizer.
//
// Builds against the host libc: dlsym(malloc) gives an address that must
// resolve to libc.so.6 through /proc/self/maps and the ELF symbol tables.

#include <dlfcn.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "symbols.h"

namespace {

int g_failures = 0;

void Check(bool cond, const char* what) {
    std::printf("%s %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) {
        ++g_failures;
    }
}

}  // namespace

int main() {
    void* lib = dlopen("libc.so.6", RTLD_NOW | RTLD_LOCAL);
    Check(lib != nullptr, "dlopen(libc.so.6)");
    if (lib == nullptr) {
        const char* err = dlerror();
        std::printf("dlerror: %s\n", err != nullptr ? err : "(none)");
        return 1;
    }

    void* fn = dlsym(lib, "malloc");
    Check(fn != nullptr, "dlsym(malloc)");
    if (fn == nullptr) {
        std::printf("dlerror: %s\n", dlerror());
        return 1;
    }

    const uint64_t addr = reinterpret_cast<uint64_t>(fn);
    qtrace::Symbolizer sym;
    qtrace::SymHit hit;
    const bool found = sym.Lookup(addr, &hit);
    Check(found, "Lookup(malloc) finds a module");
    Check(hit.module.find("libc") != std::string::npos,
          "module name contains libc");
    Check(!hit.symbol.empty(), "symbol name is not empty");
    Check(hit.symbol_addr <= addr, "symbol_addr <= function address");
    std::printf("  module=%s base=0x%llx symbol=%s symbol_addr=0x%llx "
                "offset=0x%llx\n",
                hit.module.c_str(),
                static_cast<unsigned long long>(hit.module_base),
                hit.symbol.c_str(),
                static_cast<unsigned long long>(hit.symbol_addr),
                static_cast<unsigned long long>(hit.offset));

    qtrace::SymHit miss;
    Check(!sym.Lookup(0x1, &miss), "Lookup(0x1) is not in any module");

    char buf[256];
    sym.Format(addr, buf, sizeof(buf));
    Check(std::strstr(buf, "libc") != nullptr, "Format contains libc");
    std::printf("  Format: %s\n", buf);

    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
