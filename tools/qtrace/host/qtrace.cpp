// qtrace host CLI: generate a config, push everything, inject the agent into a
// running app (or start it), fetch the traces and render them.
//
//   qtrace run --package com.example.app --module libfoo.so --symbol Java_...
//              --sig "(JLjava/lang/String;)I" [--device SERIAL] [--inject PATH]
//              [--lib PATH] [--config PATH] [--out PATH] [--launch]
//   qtrace pull --package com.example.app [-o DIR]       fetch qtrace-* from the device
//   qtrace show FILE... [--raw|--jsonl]
//   qtrace export FILE... -o DIR [--calls]               xdec tracedb engine
//
// This is a thin orchestrator around adb + hook-inject; the tracing itself
// happens inside the target process.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <limits.h>
#include <unistd.h>

#include "config.h"

// host/tracedb_export.cpp
int CommandExportDb(int argc, char** argv);

namespace {

std::string Quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

// Directory of this executable; used to resolve repo-relative defaults.
std::string ExeDir() {
    char buf[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    buf[n] = 0;
    std::string path = buf;
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

// `merge_stderr` stays off for binary transfers: adb diagnostics on stderr
// must not land inside the file being fetched.
std::string Run(const std::string& cmd, bool* ok = nullptr, bool merge_stderr = true) {
    std::string out;
    FILE* p = popen((cmd + (merge_stderr ? " 2>&1" : " 2>/dev/null")).c_str(), "r");
    if (p == nullptr) {
        if (ok) *ok = false;
        return out;
    }
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), p)) > 0) out.append(buf, n);
    const int rc = pclose(p);
    if (ok) *ok = (rc == 0);
    return out;
}

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\n' || s[b] == '\r' || s[b] == '\t')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\n' || s[e - 1] == '\r' || s[e - 1] == '\t')) e--;
    return s.substr(b, e - b);
}

void Usage() {
    fprintf(stderr,
            "qtrace - QBDI-based function tracer (host side)\n"
            "\n"
            "  qtrace run --package PKG (--symbol SYM | --offset OFF | --addr ADDR) [options]\n"
            "    --module LIB       module holding the target (default: any, for --symbol)\n"
            "    --offset OFF       target offset in --module (stripped modules)\n"
            "    --addr ADDR        absolute target address (as ASLR mapped it this run)\n"
            "    --sig SIG          Java signature, e.g. \"(JLjava/lang/String;)I\"\n"
            "    --set KEY=VALUE    any config key (repeatable), e.g. --set trace.scope=function\n"
            "    --config-file F    push this config instead of generating one (validated here)\n"
            "    --device SERIAL    adb serial (default: first device)\n"
            "    --inject PATH      host hook-inject binary (default: build path)\n"
            "    --lib PATH         host libqtrace.so (default: .build-device)\n"
            "    --config PATH      device config path (default /data/local/tmp/qtrace.cfg)\n"
            "    --out PATH         device trace path (default /data/user/0/<pkg>/files/qtrace-%%p-%%t.bin)\n"
            "    --launch           start the app before injecting\n"
            "    --mem MODE         rw|w|r|none (default none)\n"
            "    --regs MODE        changes|all|none (default changes)\n"
            "    --strings ON|OFF   BL/RET argument string probing (default off)\n"
            "    --symbols ON|OFF   symbol names per instruction (default off: module+offset)\n"
            "    --asm ON|OFF       disassembly text per instruction (default on)\n"
            "    --fp ON|OFF        q0 in return records (default off)\n"
            "    --modules LIST     extra instrumented modules, comma separated\n"
            "    --format FMT       bin|jsonl|text (default bin)\n"
            "    --entry NAME       injected entry (default qtrace_agent_main)\n"
            "    --arg STRING       argument passed to the entry (-A)\n"
            "  qtrace pull [--package PKG | --dir DIR] [-o DIR] [--device SERIAL] [--prefix NAME]\n"
            "                      fetch every trace file (one per thread) with adb exec-out\n"
            "  qtrace show FILE... [--raw|--jsonl]   (binary traces decode automatically)\n"
            "  qtrace export FILE.bin... -o DIR [--image lib.so] [--calls]\n"
            "                      write an xdec tracedb v6 engine (--calls: + <DIR>.calls)\n");
}

struct RunOptions {
    std::string package;
    std::string module;
    std::string symbol;
    std::string offset;  // target.offset (stripped modules), hex or decimal
    std::string addr;    // target.addr, absolute
    std::string sig;
    std::string device;
    std::string inject;
    std::string lib;
    std::string config = "/data/local/tmp/qtrace.cfg";
    std::string out;  // empty: default to the app's files dir
    std::string mem = "none";
    std::string regs = "changes";
    std::string strings;  // empty: device default (off)
    std::string symbols;  // empty: device default (off)
    std::string asm_text; // empty: device default (on)
    std::string fp;       // empty: device default (off)
    std::string format = "bin";
    std::string modules;
    std::string entry = "qtrace_agent_main";
    std::string arg;          // passed to the entry (-A)
    std::vector<std::string> set;  // extra "key=value" lines
    std::string config_file;  // hand-written config to push as-is
    bool launch = false;
};

std::string Adb(const std::string& device, const std::string& args) {
    std::string cmd = "adb ";
    if (!device.empty()) cmd += "-s " + Quote(device) + " ";
    return cmd + args;
}

bool ReadTextFile(const std::string& path, std::string* out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return false;
    char buf[8192];
    size_t n;
    out->clear();
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out->append(buf, n);
    const bool ok = ferror(f) == 0;
    fclose(f);
    return ok;
}

// "key=value" or "key = value" -> a "key = value" config line.
bool NormalizeSetting(const std::string& raw, std::string* line) {
    const size_t eq = raw.find('=');
    if (eq == std::string::npos) return false;
    const std::string key = Trim(raw.substr(0, eq));
    const std::string value = Trim(raw.substr(eq + 1));
    if (key.empty()) return false;
    *line = key + " = " + value;
    return true;
}

int CommandRun(const RunOptions& o) {
    const bool generated = o.config_file.empty();
    if (o.package.empty()) {
        fprintf(stderr, "qtrace run: --package is needed to locate the process\n");
        return 2;
    }
    if (generated) {
        if (o.symbol.empty() && o.offset.empty() && o.addr.empty()) {
            Usage();
            return 2;
        }
        if (!o.offset.empty() && o.module.empty()) {
            fprintf(stderr, "qtrace run: --offset is relative to --module\n");
            return 2;
        }
    }

    // Config file on the host, then on the device.
    const char* ext = o.format == "jsonl" ? ".jsonl" : (o.format == "text" ? ".txt" : ".bin");
    std::string cfg;
    if (generated) {
        const std::string out = o.out.empty()
                                    ? "/data/user/0/" + o.package + "/files/qtrace-%p-%t" + ext
                                    : o.out;
        if (!o.module.empty()) cfg += "target.module = " + o.module + "\n";
        if (!o.symbol.empty()) cfg += "target.symbol = " + o.symbol + "\n";
        if (!o.offset.empty()) cfg += "target.offset = " + o.offset + "\n";
        if (!o.addr.empty()) cfg += "target.addr = " + o.addr + "\n";
        if (!o.sig.empty()) cfg += "target.sig = " + o.sig + "\n";
        if (!o.modules.empty()) cfg += "trace.modules = " + o.modules + "\n";
        cfg += "trace.mem = " + o.mem + "\n";
        cfg += "trace.regs = " + o.regs + "\n";
        // Only write the optional features when asked for: the device-side
        // defaults are the cheap ones.
        if (!o.strings.empty()) cfg += "trace.strings = " + o.strings + "\n";
        if (!o.symbols.empty()) cfg += "trace.symbols = " + o.symbols + "\n";
        if (!o.asm_text.empty()) cfg += "trace.asm = " + o.asm_text + "\n";
        if (!o.fp.empty()) cfg += "trace.fp = " + o.fp + "\n";
        cfg += "trace.out = " + out + "\n";
        cfg += "trace.format = " + o.format + "\n";
        for (const std::string& setting : o.set) {
            std::string line;
            if (!NormalizeSetting(setting, &line)) {
                fprintf(stderr, "qtrace run: --set expects KEY=VALUE, got '%s'\n",
                        setting.c_str());
                return 2;
            }
            cfg += line + "\n";
        }
    } else if (!ReadTextFile(o.config_file, &cfg)) {
        fprintf(stderr, "cannot read %s\n", o.config_file.c_str());
        return 1;
    }

    // The device parser is compiled in: a bad key or value is reported here,
    // before anything reaches the device (on the device it only shows up in
    // logcat as "config error", and the hook is silently never installed).
    qtrace::Config parsed;
    std::string cfg_err;
    if (!qtrace::LoadConfigText(cfg.c_str(), &parsed, &cfg_err)) {
        fprintf(stderr, "config error (nothing was pushed): %s\n", cfg_err.c_str());
        return 2;
    }
    const std::string out = parsed.out;

    char host_cfg[] = "/tmp/qtrace-host-XXXXXX";
    const int cfg_fd = mkstemp(host_cfg);
    if (cfg_fd < 0) {
        fprintf(stderr, "cannot create a temporary config\n");
        return 1;
    }
    FILE* f = fdopen(cfg_fd, "w");
    if (f == nullptr) {
        close(cfg_fd);
        unlink(host_cfg);
        fprintf(stderr, "cannot write the temporary config\n");
        return 1;
    }
    fwrite(cfg.data(), 1, cfg.size(), f);
    fclose(f);

    bool ok = true;
    bool push_ok = true;
    Run(Adb(o.device, "push " + Quote(host_cfg) + " " + Quote(o.config)), &push_ok);
    if (!push_ok) {
        fprintf(stderr, "cannot push the config to %s\n", o.config.c_str());
        unlink(host_cfg);
        return 1;
    }
    Run(Adb(o.device, "push " + Quote(o.lib) + " /data/local/tmp/libqtrace.so"), &push_ok);
    if (!push_ok) {
        fprintf(stderr, "cannot push %s\n", o.lib.c_str());
        unlink(host_cfg);
        return 1;
    }
    Run(Adb(o.device, "push " + Quote(o.inject) + " /data/local/tmp/hook-inject"), &push_ok);
    unlink(host_cfg);
    if (!push_ok) {
        fprintf(stderr, "cannot push %s\n", o.inject.c_str());
        return 1;
    }
    Run(Adb(o.device, "shell chmod 755 /data/local/tmp/hook-inject"), &ok);

    if (o.launch) {
        Run(Adb(o.device,
                "shell monkey -p " + Quote(o.package) +
                    " -c android.intent.category.LAUNCHER 1"),
            &ok);
        Run("sleep 2");
    }

    std::string pid = Run(Adb(o.device, "shell pidof " + Quote(o.package)), &ok);
    while (!pid.empty() && (pid.back() == '\n' || pid.back() == '\r')) pid.pop_back();
    if (pid.empty()) {
        fprintf(stderr, "package %s is not running (use --launch)\n", o.package.c_str());
        return 1;
    }

    std::string cfg_path = o.config;
    if (out.rfind("/data/user/0/", 0) == 0) {
        std::string uid = Run(Adb(o.device,
                                  "shell su -c " +
                                      Quote("stat -c %u /data/user/0/" + o.package)));
        while (!uid.empty() && (uid.back() == '\n' || uid.back() == '\r')) uid.pop_back();
        if (!uid.empty()) {
            Run(Adb(o.device,
                    "shell su -c " +
                        Quote("mkdir -p /data/user/0/" + o.package + "/files && chown " + uid +
                              ":" + uid + " /data/user/0/" + o.package + "/files")));
            // Apps cannot read /data/local/tmp: give them their own copy.
            const std::string app_cfg = "/data/user/0/" + o.package + "/files/qtrace.cfg";
            bool copied = true;
            Run(Adb(o.device,
                    "shell su -c " +
                        Quote("cp " + o.config + " " + app_cfg + " && chown " + uid + ":" +
                              uid + " " + app_cfg + " && chmod 600 " + app_cfg)),
                &copied);
            if (copied) cfg_path = app_cfg;
        }
    }

    char su[1024];
    snprintf(su, sizeof(su),
             "shell su -c %s", Quote("/data/local/tmp/hook-inject -p " + pid +
                                     " -l /data/local/tmp/libqtrace.so -e " + o.entry +
                                     (o.arg.empty() ? " -A " + cfg_path : " -A " + o.arg)).c_str());
    printf("injecting into pid %s\n", pid.c_str());
    const std::string inject_out = Run(Adb(o.device, su), &ok);
    printf("%s", inject_out.c_str());
    if (!ok) return 1;

    const std::string hint = o.arg.empty() ? out : o.arg;
    std::string names = hint;
    for (const char* key : {"%p", "%t"}) {
        size_t at;
        while ((at = names.find(key)) != std::string::npos) names.replace(at, 2, "*");
    }
    const size_t slash = hint.rfind('/');
    const std::string dir = slash == std::string::npos ? std::string(".") : hint.substr(0, slash);
    printf("\ntrace: %s\n", hint.c_str());
    if (dir.rfind("/data/local/tmp/", 0) == 0) {
        printf("  adb pull %s ./\n", names.c_str());
    } else {
        printf("  qtrace pull --dir %s -o .%s%s\n", Quote(dir).c_str(),
               o.device.empty() ? "" : " --device ", o.device.c_str());
    }
    printf("  qtrace show <file>            decode\n");
    printf("  qtrace export <file>... -o engine --image <lib.so> --calls   xdec\n");
    return 0;
}

struct PullOptions {
    std::string package;
    std::string dir;
    std::string device;
    std::string prefix = "qtrace-";
    std::string local = ".";
};

// Fetches every trace file of a run. A pattern like qtrace-%p-%t produces one
// file per traced thread, and `adb shell cat` over a glob would concatenate
// them (a decoder stops at the second file's magic), so each is fetched
// separately through `adb exec-out`, which does not touch binary data.
int CommandPull(const PullOptions& o) {
    if (o.dir.empty() && o.package.empty()) {
        fprintf(stderr, "qtrace pull: --package or --dir is needed\n");
        return 2;
    }
    const std::string dir = o.dir.empty() ? "/data/user/0/" + o.package + "/files" : o.dir;
    // The glob must reach the device shell unquoted or `ls` looks for a file
    // literally named "qtrace-*". Keep the prefix to the characters our own
    // trace names use, so no quoting is needed around it.
    if (o.prefix.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
        std::string::npos) {
        fprintf(stderr, "qtrace pull: bad --prefix '%s'\n", o.prefix.c_str());
        return 2;
    }
    const std::string glob = dir + "/" + o.prefix + "*";
    std::string listing = Trim(Run(Adb(o.device, "shell " + Quote("ls " + glob))));
    bool su = false;
    if (listing.empty()) {
        listing = Trim(Run(Adb(o.device, "shell " + Quote("su -c " + Quote("ls " + glob)))));
        su = true;
    }
    if (listing.empty() || listing.rfind("ls:", 0) == 0 || listing.find("Permission denied") != std::string::npos ||
        listing.find("No such file") != std::string::npos) {
        fprintf(stderr, "qtrace pull: nothing matches %s on the device%s\n", glob.c_str(),
                su ? " (also tried through su)" : "");
        return 1;
    }

    int pulled = 0;
    size_t start = 0;
    while (start < listing.size()) {
        size_t end = listing.find('\n', start);
        if (end == std::string::npos) end = listing.size();
        const std::string remote = Trim(listing.substr(start, end - start));
        start = end + 1;
        if (remote.empty()) continue;
        const std::string name = remote.substr(remote.rfind('/') + 1);
        const std::string local = o.local + "/" + name;
        bool ok = false;
        const std::string data = Run(
            Adb(o.device, std::string(su ? "exec-out su -c " : "exec-out ") +
                              Quote("cat " + Quote(remote))),
            &ok, false);
        FILE* f = fopen(local.c_str(), "wb");
        if (f == nullptr) {
            fprintf(stderr, "qtrace pull: cannot create %s\n", local.c_str());
            return 1;
        }
        fwrite(data.data(), 1, data.size(), f);
        fclose(f);
        const bool binary = name.size() > 4 && name.compare(name.size() - 4, 4, ".bin") == 0;
        printf("%s -> %s (%zu bytes)%s\n", remote.c_str(), local.c_str(), data.size(),
               ok ? "" : "  [adb reported an error]");
        if (binary && (data.size() < 4 || data.compare(0, 4, "QTRB") != 0)) {
            fprintf(stderr,
                    "qtrace pull: %s is not a QTRB trace (empty file, or the process was "
                    "still holding it unflushed)\n",
                    local.c_str());
        }
        pulled++;
    }
    return pulled != 0 ? 0 : 1;
}


// ---------------------------------------------------------------------------
// Binary trace ("QTRB") reader: streams records to text or JSONL.

struct BinReader {
    FILE* f = nullptr;
    std::vector<std::string> strings;
    bool ok = true;

    bool Read(void* p, size_t n) {
        if (!ok || fread(p, 1, n, f) != n) {
            ok = false;
            return false;
        }
        return true;
    }
    bool U8(uint8_t* v) { return Read(v, 1); }
    bool U16(uint16_t* v) {
        uint8_t b[2];
        if (!Read(b, 2)) return false;
        *v = static_cast<uint16_t>(b[0] | (b[1] << 8));
        return true;
    }
    bool U32(uint32_t* v) {
        uint8_t b[4];
        if (!Read(b, 4)) return false;
        *v = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
             (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
        return true;
    }
    bool U64(uint64_t* v) {
        uint8_t b[8];
        if (!Read(b, 8)) return false;
        uint64_t x = 0;
        for (int i = 0; i < 8; i++) x |= static_cast<uint64_t>(b[i]) << (8 * i);
        *v = x;
        return true;
    }
    bool Str(std::string* out) {
        uint16_t n = 0;
        if (!U16(&n)) return false;
        out->resize(n);
        if (n != 0 && !Read(&(*out)[0], n)) return false;
        return true;
    }
    const char* S(uint32_t id) const { return id < strings.size() ? strings[id].c_str() : ""; }
    void SetStr(uint32_t id, const std::string& s) {
        if (strings.size() <= id) strings.resize(id + 1);
        strings[id] = s;
    }
};

std::string HexStr(uint64_t v) {
    char buf[32];
    snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

std::string JsonEsc(const std::string& in) {
    std::string out;
    for (unsigned char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    snprintf(b, sizeof(b), "\\u%04x", c);
                    out += b;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

const char* RegN(int reg) {
    static const char* const kNames[] = {
        "x0",  "x1",  "x2",  "x3",  "x4",  "x5",  "x6",  "x7",  "x8",  "x9",  "x10",
        "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x18", "x19", "x20", "x21",
        "x22", "x23", "x24", "x25", "x26", "x27", "x28", "x29", "lr",  "sp",  "nzcv",
    };
    return reg >= 0 && reg < static_cast<int>(sizeof(kNames) / sizeof(kNames[0]))
               ? kNames[reg]
               : "r?";
}

bool IsBinaryTrace(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return false;
    char magic[4] = {0};
    const size_t n = fread(magic, 1, 4, f);
    fclose(f);
    return n == 4 && memcmp(magic, "QTRB", 4) == 0;
}

// 0 = decoded to the end of the file, 1 = cannot open, 3 = the record stream
// is cut (a partial record, or a kind this decoder predates).
int DecodeBinaryTrace(const char* path, bool jsonl) {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        fprintf(stderr, "qtrace: cannot open %s\n", path);
        return 1;
    }
    char magic[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "QTRB", 4) != 0) {
        fclose(f);
        fprintf(stderr, "qtrace: %s is not a QTRB trace\n", path);
        return 1;
    }
    BinReader r;
    r.f = f;
    r.strings.push_back("");
    uint8_t kind = 0;
    while (r.U8(&kind)) {
        switch (kind) {
            case 0: {  // meta
                uint8_t ver = 0;
                uint16_t reserved = 0;
                uint32_t pid = 0, tid = 0;
                std::string module, target, sig, modules;
                if (!r.U8(&ver) || !r.U16(&reserved) || !r.U32(&pid) || !r.U32(&tid) ||
                    !r.Str(&module) || !r.Str(&target) || !r.Str(&sig) || !r.Str(&modules)) {
                    goto done;
                }
                uint64_t module_base = 0, tramp = 0;
                uint32_t target_off = 0, patch_insns = 0;
                if (ver >= 2 &&
                    (!r.U64(&module_base) || !r.U64(&tramp) || !r.U32(&target_off) ||
                     !r.U32(&patch_insns))) {
                    goto done;
                }
                if (jsonl) {
                    printf("{\"k\":\"meta\",\"v\":%u,\"pid\":%u,\"tid\":%u,\"module\":\"%s\","
                           "\"target\":\"%s\",\"sig\":\"%s\",\"modules\":\"%s\"",
                           ver, pid, tid, JsonEsc(module).c_str(), JsonEsc(target).c_str(),
                           JsonEsc(sig).c_str(), JsonEsc(modules).c_str());
                    if (ver >= 2) {
                        printf(",\"base\":\"%s\",\"tramp\":\"%s\",\"target_off\":%u,"
                               "\"patch\":%u",
                               HexStr(module_base).c_str(), HexStr(tramp).c_str(), target_off,
                               patch_insns);
                    }
                    printf("}\n");
                } else {
                    printf("# qtrace pid=%u tid=%u module=%s target=%s sig=%s", pid, tid,
                           module.c_str(), target.c_str(), sig.c_str());
                    if (ver >= 2) {
                        printf(" base=%s off=0x%x patch=%u tramp=%s",
                               HexStr(module_base).c_str(), target_off, patch_insns,
                               HexStr(tramp).c_str());
                    }
                    printf("\n");
                }
                break;
            }
            case 1: {  // interned string
                uint32_t id = 0;
                std::string s;
                if (!r.U32(&id) || !r.Str(&s)) goto done;
                r.SetStr(id, s);
                break;
            }
            case 2: {  // insn
                uint32_t n = 0, sym = 0, asm_id = 0;
                uint64_t pc = 0;
                uint8_t nchg = 0, flags = 0;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U32(&sym) || !r.U32(&asm_id) ||
                    !r.U8(&nchg)) {
                    goto done;
                }
                struct Chg {
                    int reg;
                    uint64_t before, after;
                } chg[32];
                for (uint8_t i = 0; i < nchg && i < 32; i++) {
                    uint8_t reg = 0;
                    if (!r.U8(&reg) || !r.U64(&chg[i].before) || !r.U64(&chg[i].after)) goto done;
                    chg[i].reg = reg;
                }
                if (!r.U8(&flags)) goto done;
                if (jsonl) {
                    printf("{\"k\":\"insn\",\"n\":%u,\"pc\":\"%s\",\"sym\":\"%s\",\"asm\":\"%s\"",
                           n, HexStr(pc).c_str(), JsonEsc(r.S(sym)).c_str(),
                           JsonEsc(r.S(asm_id)).c_str());
                    if (flags & 1) printf(",\"call\":true");
                    if (flags & 2) printf(",\"ret\":true");
                    if (nchg > 0) {
                        printf(",\"chg\":{");
                        for (uint8_t i = 0; i < nchg && i < 32; i++) {
                            if (i) printf(",");
                            printf("\"%s\":[\"%s\",\"%s\"]", RegN(chg[i].reg),
                                   HexStr(chg[i].before).c_str(), HexStr(chg[i].after).c_str());
                        }
                        printf("}");
                    }
                    printf("}\n");
                } else {
                    printf("#%u %s %s  %s", n, HexStr(pc).c_str(), r.S(sym), r.S(asm_id));
                    for (uint8_t i = 0; i < nchg && i < 32; i++) {
                        printf("  %s=%s->%s", RegN(chg[i].reg), HexStr(chg[i].before).c_str(),
                               HexStr(chg[i].after).c_str());
                    }
                    printf("\n");
                }
                break;
            }
            case 10: {  // block (trace.granularity = block)
                uint32_t n = 0;
                uint64_t pc = 0, end = 0;
                uint8_t nchg = 0;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U64(&end) || !r.U8(&nchg)) goto done;
                struct Chg {
                    int reg;
                    uint64_t before, after;
                } chg[32];
                for (uint8_t i = 0; i < nchg && i < 32; i++) {
                    uint8_t reg = 0;
                    if (!r.U8(&reg) || !r.U64(&chg[i].before) || !r.U64(&chg[i].after)) goto done;
                    chg[i].reg = reg;
                }
                if (jsonl) {
                    printf("{\"k\":\"block\",\"n\":%u,\"pc\":\"%s\",\"end\":\"%s\"",
                           n, HexStr(pc).c_str(), HexStr(end).c_str());
                    if (nchg > 0) {
                        printf(",\"chg\":{");
                        for (uint8_t i = 0; i < nchg && i < 32; i++) {
                            if (i) printf(",");
                            printf("\"%s\":[\"%s\",\"%s\"]", RegN(chg[i].reg),
                                   HexStr(chg[i].before).c_str(), HexStr(chg[i].after).c_str());
                        }
                        printf("}");
                    }
                    printf("}\n");
                } else {
                    printf("#%u block %s..%s", n, HexStr(pc).c_str(), HexStr(end).c_str());
                    for (uint8_t i = 0; i < nchg && i < 32; i++) {
                        printf("  %s=%s->%s", RegN(chg[i].reg), HexStr(chg[i].before).c_str(),
                               HexStr(chg[i].after).c_str());
                    }
                    printf("\n");
                }
                break;
            }
            case 3: {  // mem
                uint32_t n = 0, size = 0;
                uint8_t op = 0, has_value = 0;
                uint64_t addr = 0, value = 0;
                std::string text;
                if (!r.U32(&n) || !r.U8(&op) || !r.U64(&addr) || !r.U32(&size) ||
                    !r.U8(&has_value) || !r.U64(&value) || !r.Str(&text)) {
                    goto done;
                }
                if (jsonl) {
                    printf("{\"k\":\"mem\",\"n\":%u,\"op\":\"%s\",\"addr\":\"%s\",\"sz\":%u",
                           n, op ? "w" : "r", HexStr(addr).c_str(), size);
                    if (has_value) printf(",\"val\":\"%s\"", HexStr(value).c_str());
                    if (!text.empty()) printf(",\"str\":\"%s\"", JsonEsc(text).c_str());
                    printf("}\n");
                } else {
                    printf("#%u mem %s %s sz=%u", n, op ? "w" : "r", HexStr(addr).c_str(), size);
                    if (has_value) printf(" val=%s", HexStr(value).c_str());
                    if (!text.empty()) printf(" %s", text.c_str());
                    printf("\n");
                }
                break;
            }
            case 11: {  // mem_pc (block granularity: access tagged with its pc)
                uint64_t pc = 0, addr = 0, value = 0;
                uint32_t size = 0;
                uint8_t op = 0, has_value = 0;
                if (!r.U64(&pc) || !r.U8(&op) || !r.U64(&addr) || !r.U32(&size) ||
                    !r.U8(&has_value) || !r.U64(&value)) {
                    goto done;
                }
                if (jsonl) {
                    printf("{\"k\":\"mem_pc\",\"pc\":\"%s\",\"op\":\"%s\",\"addr\":\"%s\",\"sz\":%u",
                           HexStr(pc).c_str(), op ? "w" : "r", HexStr(addr).c_str(), size);
                    if (has_value) printf(",\"val\":\"%s\"", HexStr(value).c_str());
                    printf("}\n");
                } else {
                    printf("mem_pc %s %s %s sz=%u", HexStr(pc).c_str(), op ? "w" : "r",
                           HexStr(addr).c_str(), size);
                    if (has_value) printf(" val=%s", HexStr(value).c_str());
                    printf("\n");
                }
                break;
            }
            case 4: {  // call
                uint32_t n = 0, sym = 0;
                uint64_t pc = 0, target = 0;
                uint64_t args[8] = {0};
                uint8_t nstr = 0;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U64(&target) || !r.U32(&sym)) goto done;
                for (int i = 0; i < 8; i++) {
                    if (!r.U64(&args[i])) goto done;
                }
                if (!r.U8(&nstr)) goto done;
                struct ArgStr {
                    int idx;
                    std::string text;
                } strs[8];
                uint8_t got = 0;
                for (uint8_t i = 0; i < nstr && got < 8; i++) {
                    uint8_t idx = 0;
                    if (!r.U8(&idx) || !r.Str(&strs[got].text)) goto done;
                    strs[got].idx = idx;
                    got++;
                }
                if (jsonl) {
                    printf("{\"k\":\"call\",\"n\":%u,\"pc\":\"%s\",\"tgt\":\"%s\",\"sym\":\"%s\","
                           "\"args\":{",
                           n, HexStr(pc).c_str(), HexStr(target).c_str(), JsonEsc(r.S(sym)).c_str());
                    for (int i = 0; i < 8; i++) {
                        if (i) printf(",");
                        printf("\"%s\":\"%s\"", RegN(i), HexStr(args[i]).c_str());
                    }
                    printf("}");
                    if (got > 0) {
                        printf(",\"strs\":{");
                        for (uint8_t i = 0; i < got; i++) {
                            if (i) printf(",");
                            printf("\"%s\":\"%s\"", RegN(strs[i].idx), JsonEsc(strs[i].text).c_str());
                        }
                        printf("}");
                    }
                    printf("}\n");
                } else {
                    printf("#%u call %s %s  args:", n, HexStr(pc).c_str(), r.S(sym));
                    for (int i = 0; i < 8; i++) printf(" %s=%s", RegN(i), HexStr(args[i]).c_str());
                    for (uint8_t i = 0; i < got; i++) {
                        printf("  %s=%s", RegN(strs[i].idx), strs[i].text.c_str());
                    }
                    printf("\n");
                }
                break;
            }
            case 5: {  // ret
                uint32_t n = 0;
                uint64_t pc = 0, x0 = 0;
                uint8_t has_q0 = 0;
                uint64_t q0[2] = {0, 0};
                std::string text;
                if (!r.U32(&n) || !r.U64(&pc) || !r.U64(&x0) || !r.U8(&has_q0)) goto done;
                if (has_q0 && (!r.U64(&q0[0]) || !r.U64(&q0[1]))) goto done;
                if (!r.Str(&text)) goto done;
                if (jsonl) {
                    printf("{\"k\":\"ret\",\"n\":%u,\"pc\":\"%s\",\"x0\":\"%s\"", n,
                           HexStr(pc).c_str(), HexStr(x0).c_str());
                    if (has_q0) {
                        printf(",\"q0\":\"0x%016llx%016llx\"",
                               static_cast<unsigned long long>(q0[1]),
                               static_cast<unsigned long long>(q0[0]));
                    }
                    if (!text.empty()) printf(",\"str\":\"%s\"", JsonEsc(text).c_str());
                    printf("}\n");
                } else {
                    printf("#%u ret %s x0=%s", n, HexStr(pc).c_str(), HexStr(x0).c_str());
                    if (!text.empty()) printf(" %s", text.c_str());
                    printf("\n");
                }
                break;
            }
            case 6: {  // jni args
                uint32_t n = 0;
                uint16_t count = 0;
                if (!r.U32(&n) || !r.U16(&count)) goto done;
                if (jsonl) printf("{\"k\":\"jni\",\"n\":%u,\"args\":[", n);
                else printf("#%u jni", n);
                for (uint16_t i = 0; i < count; i++) {
                    uint8_t index = 0, type = 0;
                    std::string text;
                    if (!r.U8(&index) || !r.U8(&type) || !r.Str(&text)) goto done;
                    if (jsonl) {
                        if (i) printf(",");
                        printf("{\"i\":%u,\"t\":\"%c\"", index,
                               type != 0 ? static_cast<char>(type) : '?');
                        if (!text.empty()) printf(",\"v\":\"%s\"", JsonEsc(text).c_str());
                        printf("}");
                    } else {
                        printf(" %u:%c=%s", index, type != 0 ? static_cast<char>(type) : '?',
                               text.empty() ? "?" : text.c_str());
                    }
                }
                printf(jsonl ? "]}\n" : "\n");
                break;
            }
            case 7: {  // jni return
                uint32_t n = 0;
                std::string text;
                if (!r.U32(&n) || !r.Str(&text)) goto done;
                if (jsonl) {
                    printf("{\"k\":\"jniret\",\"n\":%u", n);
                    if (!text.empty()) printf(",\"v\":\"%s\"", JsonEsc(text).c_str());
                    printf("}\n");
                } else {
                    printf("#%u jniret %s\n", n, text.c_str());
                }
                break;
            }
            case 8: {  // end
                uint32_t reason = 0;
                uint64_t insns = 0, ret = 0;
                std::string text;
                if (!r.U32(&reason) || !r.U64(&insns) || !r.U64(&ret) || !r.Str(&text)) {
                    goto done;
                }
                if (jsonl) {
                    printf("{\"k\":\"end\",\"reason\":\"%s\",\"insns\":%llu,\"ret\":\"%s\"",
                           JsonEsc(r.S(reason)).c_str(),
                           static_cast<unsigned long long>(insns), HexStr(ret).c_str());
                    if (!text.empty()) printf(",\"str\":\"%s\"", JsonEsc(text).c_str());
                    printf("}\n");
                } else {
                    printf("# end reason=%s insns=%llu ret=%s\n", r.S(reason),
                           static_cast<unsigned long long>(insns), HexStr(ret).c_str());
                }
                break;
            }
            case 9: {  // truncation marker
                uint64_t total = 0;
                if (!r.U64(&total)) goto done;
                if (jsonl) {
                    printf("{\"k\":\"truncated\",\"bytes\":%llu}\n",
                           static_cast<unsigned long long>(total));
                } else {
                    printf("# trace truncated: budget of %llu bytes exhausted\n",
                           static_cast<unsigned long long>(total));
                }
                break;
            }
            default:
                goto done;  // unknown record: stop decoding
        }
    }
    fclose(f);
    return 0;
done:
    {
        const long at = ftell(f);
        fclose(f);
        fprintf(stderr,
                "qtrace: %s: the record stream is cut at byte %ld (a partial record, or a "
                "kind this build does not know); the records before it are shown\n",
                path, at);
    }
    return 3;
}

bool ShowTextTrace(const char* path, bool raw);

int CommandShow(int argc, char** argv) {
    std::vector<std::string> paths;
    bool raw = false;
    bool jsonl = false;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--raw") == 0) raw = true;
        else if (strcmp(argv[i], "--jsonl") == 0) jsonl = true;
        else paths.push_back(argv[i]);
    }
    if (paths.empty()) {
        Usage();
        return 2;
    }
    // Several files (one per traced thread) are rendered back to back; each
    // starts with its own meta record.
    int rc = 0;
    for (const std::string& path : paths) {
        int r = 0;
        if (IsBinaryTrace(path.c_str())) {
            r = DecodeBinaryTrace(path.c_str(), jsonl);
        } else {
            r = ShowTextTrace(path.c_str(), raw) ? 0 : 1;
        }
        if (r != 0) rc = r;
    }
    return rc;
}

bool ShowTextTrace(const char* path, bool raw) {
    FILE* f = fopen(path, "r");
    if (f == nullptr) {
        fprintf(stderr, "cannot open %s\n", path);
        return false;
    }
    char line[8192];
    while (fgets(line, sizeof(line), f) != nullptr) {
        if (raw) {
            fputs(line, stdout);
            continue;
        }
        // Compact rendering: "<kind> <fields>" with the JSON stripped down.
        const char* k = strstr(line, "\"k\":\"");
        if (k == nullptr) {
            fputs(line, stdout);
            continue;
        }
        k += 5;
        const char* ke = strchr(k, '"');
        if (ke == nullptr) continue;
        printf("%-5.*s ", static_cast<int>(ke - k), k);
        const char* fields[] = {"n", "pc",   "sym", "asm", "op",   "addr", "sz", "val",
                                "str", "tgt", "x0", "q0", "v", "reason", "insns", "ret"};
        // Finds `"name":` only at the top level of the record (depth 1), so a
        // key appearing inside "chg"/"args" does not shadow it.
        auto find_top = [&](const char* name) -> const char* {
            char pat[40];
            snprintf(pat, sizeof(pat), "\"%s\":", name);
            const size_t pat_len = strlen(pat);
            int depth = 0;
            bool in_string = false;
            for (const char* p = line; *p != 0; p++) {
                if (in_string) {
                    if (*p == '\\' && p[1] != 0) {
                        p++;
                    } else if (*p == '"') {
                        in_string = false;
                    }
                    continue;
                }
                if (*p == '"') {
                    if (depth == 1 && strncmp(p, pat, pat_len) == 0) return p;
                    in_string = true;
                } else if (*p == '{' || *p == '[') {
                    depth++;
                } else if (*p == '}' || *p == ']') {
                    depth--;
                }
            }
            return nullptr;
        };
        auto print_object = [&](const char* name) {
            char pat[40];
            snprintf(pat, sizeof(pat), "\"%s\":", name);
            const char* p = find_top(name);
            if (p == nullptr) return;
            p += strlen(pat);
            if (*p != '{' && *p != '[') return;
            const char open = *p;
            const char close = open == '{' ? '}' : ']';
            int depth = 0;
            const char* q = p;
            for (; *q != 0; q++) {
                if (*q == open) depth++;
                else if (*q == close) {
                    depth--;
                    if (depth == 0) {
                        q++;
                        break;
                    }
                }
            }
            printf("%s=%.*s ", name, static_cast<int>(q - p), p);
        };
        for (const char* name : fields) {
            char pat[40];
            snprintf(pat, sizeof(pat), "\"%s\":", name);
            const char* p = find_top(name);
            if (p == nullptr) continue;
            p += strlen(pat);
            const char* end = p;
            if (*p == '"') {
                // String value: scan to the closing quote, honouring escapes.
                p++;
                end = p;
                while (*end != 0 && *end != '"') {
                    if (*end == '\\' && end[1] != 0) end++;
                    end++;
                }
            } else {
                while (*end != 0 && *end != ',' && *end != '}') end++;
            }
            if (end > p) {
                // Unescape the JSON escapes the trace writer emits.
                std::string val;
                for (const char* q = p; q < end; q++) {
                    if (*q == '\\' && q + 1 < end) {
                        switch (q[1]) {
                            case 't': val += '\t'; q++; continue;
                            case 'n': val += '\n'; q++; continue;
                            case 'r': val += '\r'; q++; continue;
                            case '"': val += '"'; q++; continue;
                            case '\\': val += '\\'; q++; continue;
                            default: break;
                        }
                    }
                    val += *q;
                }
                printf("%s=%s ", name, val.c_str());
            }
        }
        print_object("chg");
        print_object("args");
        print_object("strs");
        printf("\n");
    }
    fclose(f);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        Usage();
        return 2;
    }
    const std::string cmd = argv[1];
    if (cmd == "run") {
        RunOptions o;
        // Defaults derived from the executable location:
        //   <repo>/tools/qtrace/.build-host/qtrace
        const std::string exe = ExeDir();
        o.inject = exe + "/../../../app/src/main/cpp/injector/.build/hook-inject";
        o.lib = exe + "/../.build-device/libqtrace.so";
        for (int i = 2; i < argc; i++) {
            const std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc) {
                    Usage();
                    exit(2);
                }
                return argv[++i];
            };
            if (a == "--package") o.package = next();
            else if (a == "--module") o.module = next();
            else if (a == "--symbol") o.symbol = next();
            else if (a == "--offset") o.offset = next();
            else if (a == "--addr") o.addr = next();
            else if (a == "--set") o.set.push_back(next());
            else if (a == "--config-file") o.config_file = next();
            else if (a == "--sig") o.sig = next();
            else if (a == "--device") o.device = next();
            else if (a == "--inject") o.inject = next();
            else if (a == "--lib") o.lib = next();
            else if (a == "--config") o.config = next();
            else if (a == "--out") o.out = next();
            else if (a == "--mem") o.mem = next();
            else if (a == "--regs") o.regs = next();
            else if (a == "--strings") o.strings = next();
            else if (a == "--symbols") o.symbols = next();
            else if (a == "--asm") o.asm_text = next();
            else if (a == "--fp") o.fp = next();
            else if (a == "--modules") o.modules = next();
            else if (a == "--format") o.format = next();
            else if (a == "--entry") o.entry = next();
            else if (a == "--arg") o.arg = next();
            else if (a == "--launch") o.launch = true;
            else {
                Usage();
                return 2;
            }
        }
        return CommandRun(o);
    }
    if (cmd == "pull") {
        PullOptions o;
        for (int i = 2; i < argc; i++) {
            const std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc) {
                    Usage();
                    exit(2);
                }
                return argv[++i];
            };
            if (a == "--package") o.package = next();
            else if (a == "--dir") o.dir = next();
            else if (a == "-o" || a == "--out") o.local = next();
            else if (a == "--device") o.device = next();
            else if (a == "--prefix") o.prefix = next();
            else {
                Usage();
                return 2;
            }
        }
        return CommandPull(o);
    }
    if (cmd == "show") return CommandShow(argc, argv);
    if (cmd == "export") return CommandExportDb(argc, argv);
    Usage();
    return 2;
}
