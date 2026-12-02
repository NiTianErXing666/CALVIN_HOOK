#include "handler_build.h"

#include <dirent.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace sohook {

namespace {

std::string Quote(const std::string &s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

bool Run(const std::string &cmd, std::string *out) {
    std::string full = cmd + " 2>&1";
    FILE *p = popen(full.c_str(), "r");
    if (!p) {
        *out = "popen failed";
        return false;
    }
    char buf[4096];
    out->clear();
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), p)) > 0) out->append(buf, n);
    int rc = pclose(p);
    return rc == 0;
}

bool ReadFile(const std::string &path, std::vector<uint8_t> *out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    std::streamoff size = f.tellg();
    if (size < 0) return false;
    f.seekg(0, std::ios::beg);
    out->resize(static_cast<size_t>(size));
    if (size > 0) f.read(reinterpret_cast<char *>(out->data()), size);
    return true;
}

std::vector<std::string> Split(const std::string &s) {
    std::vector<std::string> out;
    std::istringstream iss(s);
    std::string t;
    while (iss >> t) out.push_back(t);
    return out;
}

struct SectionInfo {
    std::string name;
    uint64_t addr = 0;
    uint64_t size = 0;
};

bool ReadSections(const std::string &readelf, const std::string &elf,
                  std::vector<SectionInfo> *out, std::string *err) {
    std::string text;
    if (!Run(Quote(readelf) + " -S " + Quote(elf), &text)) {
        *err = "llvm-readelf failed:\n" + text;
        return false;
    }
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.size() < 4 || line[0] != ' ' || line[1] != ' ' || line[2] != '[') continue;
        std::vector<std::string> t = Split(line);
        // "[", "N]", name, type, address, offset, size, ...
        if (t.size() < 7 || t[0] != "[") continue;
        SectionInfo info;
        info.name = t[2];
        info.addr = strtoull(t[4].c_str(), nullptr, 16);
        info.size = strtoull(t[6].c_str(), nullptr, 16);
        out->push_back(info);
    }
    return true;
}

std::vector<long> VersionKey(const std::string &s) {
    std::vector<long> v;
    std::string cur;
    for (char c : s) {
        if (c == '.') {
            if (!cur.empty()) v.push_back(strtol(cur.c_str(), nullptr, 10));
            cur.clear();
        } else if (isdigit(static_cast<unsigned char>(c))) {
            cur += c;
        } else {
            break;
        }
    }
    if (!cur.empty()) v.push_back(strtol(cur.c_str(), nullptr, 10));
    return v;
}

bool VersionLess(const std::string &a, const std::string &b) {
    std::vector<long> va = VersionKey(a), vb = VersionKey(b);
    for (size_t i = 0; i < std::max(va.size(), vb.size()); i++) {
        long x = i < va.size() ? va[i] : 0;
        long y = i < vb.size() ? vb[i] : 0;
        if (x != y) return x < y;
    }
    return false;
}

}  // namespace

bool FindNdk(std::string *ndk, std::string *err) {
    namespace fs = std::filesystem;
    const char *env = getenv("ANDROID_NDK_HOME");
    if (!env || !*env) env = getenv("ANDROID_NDK_ROOT");
    if (env && *env) {
        *ndk = env;
        return true;
    }
    std::vector<std::string> candidates;
    auto add_dir = [&](const std::string &dir) {
        std::error_code ec;
        if (!std::filesystem::is_directory(dir, ec)) return;
        for (const auto &entry : std::filesystem::directory_iterator(dir)) {
            if (!entry.is_directory()) continue;
            std::string p = entry.path().string();
            if (std::filesystem::exists(p + "/toolchains/llvm/prebuilt/linux-x86_64/bin/clang")) {
                candidates.push_back(p);
            }
        }
    };
    const char *home = getenv("HOME");
    if (home && *home) add_dir(std::string(home) + "/Android/Sdk/ndk");
    const char *android_home = getenv("ANDROID_HOME");
    if (android_home && *android_home) add_dir(std::string(android_home) + "/ndk");
    if (candidates.empty()) {
        *err = "no NDK found; set ANDROID_NDK_HOME";
        return false;
    }
    std::vector<std::string> numeric;
    for (const std::string &c : candidates) {
        std::string base = fs::path(c).filename().string();
        if (!VersionKey(base).empty()) numeric.push_back(c);
    }
    if (numeric.empty()) {
        *err = "no usable NDK found; set ANDROID_NDK_HOME";
        return false;
    }
    std::sort(numeric.begin(), numeric.end(), [](const std::string &a, const std::string &b) {
        return VersionLess(fs::path(a).filename().string(), fs::path(b).filename().string());
    });
    *ndk = numeric.back();
    return true;
}

bool BuildHandler(const std::string &source, const std::vector<std::string> &handler_symbols,
                  const std::vector<std::string> &includes,
                  const std::vector<std::string> &cflags, const std::string &ndk,
                  const std::string &workdir, uint64_t text_base, uint64_t data_base,
                  uint64_t bss_base, const std::vector<HandlerDefsym> &defsyms_in,
                  const OrigResolver &resolve_orig,
                  HandlerBlob *out, std::string *err) {
    namespace fs = std::filesystem;
    const std::string bin = ndk + "/toolchains/llvm/prebuilt/linux-x86_64/bin";
    const std::string clang = bin + "/clang";
    const std::string ld = bin + "/ld.lld";
    const std::string objcopy = bin + "/llvm-objcopy";
    const std::string nm = bin + "/llvm-nm";
    const std::string readelf = bin + "/llvm-readelf";
    for (const std::string &p : {clang, ld, objcopy, nm, readelf}) {
        if (!fs::exists(p)) {
            *err = "missing NDK tool: " + p;
            return false;
        }
    }

    const std::string rt_src = std::string(SOHOOK_RUNTIME_DIR) + "/sohook_rt.c";
    const std::string self_src = std::string(SOHOOK_RUNTIME_DIR) + "/sohook_self.S";
    if (!fs::exists(rt_src) || !fs::exists(self_src)) {
        *err = "missing runtime source: " + rt_src;
        return false;
    }

    // No -DSOHOOK_TEXT_BASE: a compile-time base changes sohook_base()'s code
    // size between the two link passes and shifts every function after it.
    // The base is a linker-script symbol instead (direct ADRP/ADD, no GOT).
    const std::string common =
        std::string("--target=aarch64-linux-android21 -fPIC -O2 -ffreestanding -fno-exceptions "
                    "-fno-rtti -fno-stack-protector -fno-unwind-tables "
                    "-fno-asynchronous-unwind-tables -fvisibility=hidden -mno-outline-atomics "
                    "-mbranch-protection=bti");
    std::string inc;
    for (const std::string &d : includes) inc += " -I" + Quote(d);
    inc += " -I" + Quote(std::string(SOHOOK_RUNTIME_DIR));
    std::string extra;
    for (const std::string &f : cflags) extra += " " + Quote(f);

    const std::string handler_o = workdir + "/handler.o";
    const std::string rt_o = workdir + "/rt.o";
    const std::string self_o = workdir + "/self.o";
    const std::string script = workdir + "/payload.ld";
    const std::string blob = workdir + "/blob.elf";
    const std::string copy = workdir + "/blob.copy.elf";

    std::string cmd = Quote(clang) + " " + common + inc + extra + " -c " + Quote(source) + " -o " +
                      Quote(handler_o);
    std::string log;
    if (!Run(cmd, &log)) {
        *err = "handler compile failed:\n" + log;
        return false;
    }
    cmd = Quote(clang) + " " + common + " -I" + Quote(std::string(SOHOOK_RUNTIME_DIR)) + " -c " +
          Quote(rt_src) + " -o " + Quote(rt_o);
    if (!Run(cmd, &log)) {
        *err = "runtime compile failed:\n" + log;
        return false;
    }
    cmd = Quote(clang) + " " + common + " -c " + Quote(self_src) + " -o " + Quote(self_o);
    if (!Run(cmd, &log)) {
        *err = "self label compile failed:\n" + log;
        return false;
    }

    // sohook_orig_<name> references for hooks that are not installed in this
    // run resolve to <name>'s own entry (still the original code).
    std::vector<HandlerDefsym> defsyms = defsyms_in;
    {
        std::string undef;
        if (!Run(Quote(nm) + " -u --format=posix " + Quote(handler_o), &undef)) {
            *err = "llvm-nm failed:\n" + undef;
            return false;
        }
        const std::string prefix = "sohook_orig_";
        std::string missing;
        std::istringstream iss(undef);
        std::string line;
        while (std::getline(iss, line)) {
            std::vector<std::string> t = Split(line);
            if (t.empty() || t[0].rfind(prefix, 0) != 0) continue;
            bool have = false;
            for (const HandlerDefsym &d : defsyms) have |= d.name == t[0];
            if (have) continue;
            uint64_t vaddr = 0;
            if (resolve_orig && resolve_orig(t[0].substr(prefix.size()), &vaddr)) {
                defsyms.push_back({t[0], vaddr});
            } else {
                missing += " " + t[0];
            }
        }
        if (!missing.empty()) {
            *err = "handler references" + missing +
                   " but those symbols are neither hooked in this run nor exported by the target";
            return false;
        }
    }

    std::ofstream ldscript(script);
    ldscript << "SECTIONS {\n"
             << "  . = 0x" << std::hex << text_base << ";\n"
             << "  .text : { *(.text .text.*) }\n"
             << "  .rodata : { *(.rodata .rodata.*) }\n"
             << "  . = 0x" << std::hex << data_base << ";\n"
             << "  .data : { *(.data .data.*) *(.data.rel.ro .data.rel.ro.*) }\n"
             << "  . = 0x" << std::hex << bss_base << ";\n"
             << "  .bss (NOLOAD) : { *(.bss .bss.*) *(COMMON) }\n"
             << "}\n";
    ldscript.close();

    std::string defs;
    for (const HandlerDefsym &d : defsyms) {
        char buf[64];
        snprintf(buf, sizeof(buf), " --defsym=%s=0x%" PRIx64, d.name.c_str(), d.value);
        defs += buf;
    }
    // --no-relax: lld would otherwise turn ADRP+ADD into ADR depending on the
    // symbol's distance, so code size (and every offset after it) would differ
    // between the placeholder pass and the final link.
    cmd = Quote(ld) + " --no-relax -T " + Quote(script) + " -o " + Quote(blob) +
          " --entry=0 --no-undefined" + defs + " " + Quote(self_o) + " " + Quote(rt_o) + " " +
          Quote(handler_o);
    if (!Run(cmd, &log)) {
        *err = "handler link failed:\n" + log;
        return false;
    }

    // Symbol offsets.
    std::string nmout;
    if (!Run(Quote(nm) + " --defined-only --format=posix " + Quote(blob), &nmout)) {
        *err = "llvm-nm failed:\n" + nmout;
        return false;
    }
    out->handler_offsets.assign(handler_symbols.size(), 0);
    std::vector<bool> found(handler_symbols.size(), false);
    bool have_self = false, have_slot = false;
    uint64_t slot_value = 0;
    std::istringstream iss(nmout);
    std::string line;
    while (std::getline(iss, line)) {
        std::vector<std::string> t = Split(line);
        if (t.size() < 3) continue;
        uint64_t value = strtoull(t[2].c_str(), nullptr, 16);
        for (size_t i = 0; i < handler_symbols.size(); i++) {
            if (t[0] == handler_symbols[i]) {
                out->handler_offsets[i] = value - text_base;
                found[i] = true;
            }
        }
        if (t[0] == "sohook_self") have_self = true;
        if (t[0] == "sohook_text_base_slot") {
            have_slot = true;
            slot_value = value;
        }
    }
    for (size_t i = 0; i < handler_symbols.size(); i++) {
        if (!found[i]) {
            *err = "handler symbol not found in the blob: " + handler_symbols[i];
            return false;
        }
    }
    if (!have_self || !have_slot) {
        *err = "internal error: sohook_self/sohook_text_base_slot missing from the blob";
        return false;
    }

    // Section sizes, real placement, and a GOT check.
    std::vector<SectionInfo> secs;
    if (!ReadSections(readelf, blob, &secs, err)) return false;
    bool have_text = false, have_rodata = false, have_data = false;
    for (const SectionInfo &s : secs) {
        if (s.size == 0) continue;
        if (s.name == ".got" || s.name == ".got.plt") {
            *err = "handler produces a GOT (" + s.name +
                   "); compile it position-independent without imported data";
            return false;
        }
        if (s.name == ".rela.dyn" || s.name == ".rela.plt" || s.name == ".rela.text") {
            *err = "handler needs dynamic relocations (" + s.name + "); it must be self-contained";
            return false;
        }
        // The linker script only keeps .text/.rodata/.data/.bss, and the blob
        // gets no init call: anything with its own start-up would be dropped.
        if (s.name == ".init_array" || s.name == ".fini_array" || s.name == ".ctors" ||
            s.name == ".ctors.65535" || s.name.rfind(".ctors.", 0) == 0) {
            *err = "handler has static constructors (" + s.name +
                   "); they would never run - initialise lazily instead";
            return false;
        }
        if (s.name == ".tdata" || s.name == ".tbss" || s.name == ".eh_frame" ||
            s.name == ".ARM.exidx") {
            *err = "handler uses an unsupported section: " + s.name;
            return false;
        }
        if (s.name == ".text") {
            have_text = true;
            out->text_offset = s.addr - text_base;
        } else if (s.name == ".rodata") {
            have_rodata = true;
            out->rodata_offset = s.addr - text_base;
        } else if (s.name == ".data") {
            have_data = true;
            out->data_offset = s.addr - data_base;
        } else if (s.name == ".bss") {
            out->bss_size = static_cast<size_t>(s.size);
            out->bss_offset = s.addr - bss_base;
        }
    }
    if (!have_text) {
        *err = "handler blob has no .text";
        return false;
    }

    const std::string text_bin = workdir + "/text.bin";
    const std::string rodata_bin = workdir + "/rodata.bin";
    const std::string data_bin = workdir + "/data.bin";
    std::error_code ec;
    fs::remove(text_bin, ec);
    fs::remove(rodata_bin, ec);
    fs::remove(data_bin, ec);
    std::string dump;
    dump += " --dump-section .text=" + Quote(text_bin);
    if (have_rodata) dump += " --dump-section .rodata=" + Quote(rodata_bin);
    if (have_data) dump += " --dump-section .data=" + Quote(data_bin);
    {
        cmd = Quote(objcopy) + dump + " " + Quote(blob) + " " + Quote(copy);
        if (!Run(cmd, &log)) {
            *err = "llvm-objcopy failed:\n" + log;
            return false;
        }
    }
    if (!ReadFile(text_bin, &out->text)) {
        *err = "cannot read .text dump";
        return false;
    }
    if (have_rodata && !ReadFile(rodata_bin, &out->rodata)) {
        *err = "cannot read .rodata dump";
        return false;
    }
    if (have_data && !ReadFile(data_bin, &out->data)) {
        *err = "cannot read .data dump";
        return false;
    }
    // A handler with no strings can end up with no .rodata at all; give it a
    // synthetic offset right after .text so the section map stays consistent.
    if (!have_rodata) {
        out->rodata_offset = (out->text_offset + out->text.size() + 15) & ~uint64_t(15);
    }
    // Stamp the link-time base into the runtime's slot (see sohook_rt.c).
    if (slot_value < data_base || slot_value + 8 > data_base + out->data.size()) {
        *err = "sohook_text_base_slot is not inside the blob's .data";
        return false;
    }
    const size_t slot_off = static_cast<size_t>(slot_value - data_base);
    std::memcpy(out->data.data() + slot_off, &text_base, 8);
    return true;
}

}  // namespace sohook
