#include "config.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace qtrace {
namespace {

bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' ||
           c == '\v';
}

std::string Trim(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && IsSpace(s[b])) ++b;
    while (e > b && IsSpace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

std::string Lower(const std::string& s) {
    std::string r = s;
    for (char& c : r) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return r;
}

// Parses a decimal or 0x-prefixed hexadecimal unsigned 64-bit value.
bool ParseU64(const std::string& s, uint64_t* out) {
    if (s.empty() || s[0] == '-') return false;
    int base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
    }
    errno = 0;
    char* end = nullptr;
    unsigned long long v = strtoull(s.c_str(), &end, base);
    if (errno != 0 || end == s.c_str() || *end != '\0') return false;
    *out = (uint64_t)v;
    return true;
}

bool ParseBoolValue(const std::string& s, bool* out) {
    const std::string v = Lower(s);
    if (v == "on" || v == "1" || v == "true") {
        *out = true;
        return true;
    }
    if (v == "off" || v == "0" || v == "false") {
        *out = false;
        return true;
    }
    return false;
}

std::string LineError(int line, const std::string& what) {
    return "line " + std::to_string(line) + ": " + what;
}

std::string BadValue(int line, const std::string& key,
                     const std::string& value) {
    return LineError(line, "bad value for '" + key + "': '" + value + "'");
}

bool ParseConfigStream(std::istream& in, Config* cfg, std::string* err) {
    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        const std::string text = Trim(line);
        if (text.empty()) continue;

        const size_t eq = text.find('=');
        if (eq == std::string::npos) {
            *err = LineError(line_no, "missing '='");
            return false;
        }
        const std::string key = Trim(text.substr(0, eq));
        const std::string value = Trim(text.substr(eq + 1));
        if (key.empty()) {
            *err = LineError(line_no, "empty key");
            return false;
        }

        if (key == "target.module") {
            cfg->module = value;
        } else if (key == "target.symbol") {
            cfg->symbol = value;
        } else if (key == "target.addr") {
            uint64_t v = 0;
            if (!ParseU64(value, &v)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
            cfg->addr = v;
            cfg->have_addr = true;
        } else if (key == "target.offset") {
            uint64_t v = 0;
            if (!ParseU64(value, &v)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
            cfg->offset = v;
            cfg->have_offset = true;
        } else if (key == "target.sig") {
            cfg->signature = value;
        } else if (key == "trace.modules") {
            cfg->extra_modules = value;
        } else if (key == "trace.regs") {
            const std::string v = Lower(value);
            if (v == "none") {
                cfg->regs = RegsMode::None;
            } else if (v == "changes") {
                cfg->regs = RegsMode::Changes;
            } else if (v == "all") {
                cfg->regs = RegsMode::All;
            } else {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.granularity") {
            const std::string v = Lower(value);
            if (v == "insn") {
                cfg->granularity = Granularity::Inst;
            } else if (v == "block") {
                cfg->granularity = Granularity::Block;
            } else {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.mem") {
            const std::string v = Lower(value);
            if (v == "none") {
                cfg->mem = MemMode::None;
            } else if (v == "r") {
                cfg->mem = MemMode::Read;
            } else if (v == "w") {
                cfg->mem = MemMode::Write;
            } else if (v == "rw") {
                cfg->mem = MemMode::ReadWrite;
            } else {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.strings") {
            if (!ParseBoolValue(value, &cfg->strings)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.symbols") {
            if (!ParseBoolValue(value, &cfg->symbols)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.calls") {
            if (!ParseBoolValue(value, &cfg->calls)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.syscalls") {
            if (!ParseBoolValue(value, &cfg->syscalls)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.calls_only") {
            if (!ParseBoolValue(value, &cfg->calls_only)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.asm") {
            if (!ParseBoolValue(value, &cfg->asm_text)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.fp") {
            if (!ParseBoolValue(value, &cfg->fp)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.repeat") {
            if (!ParseU64(value, &cfg->repeat)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.always") {
            cfg->always = value;
        } else if (key == "trace.max_insns") {
            if (!ParseU64(value, &cfg->max_insns)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.max_mem") {
            if (!ParseU64(value, &cfg->max_mem)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.max_bytes") {
            uint64_t v = 0;
            // 0 = unlimited; otherwise 1 MiB .. 5 GiB.
            if (!ParseU64(value, &v) || (v != 0 && (v < (1ull << 20) || v > (5ull << 30)))) {
                *err = BadValue(line_no, key, value);
                return false;
            }
            cfg->max_bytes = v;
        } else if (key == "trace.scope") {
            if (value == "module") {
                cfg->scope_function = false;
            } else if (value == "function") {
                cfg->scope_function = true;
            } else {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.scope_bytes") {
            uint64_t v = 0;
            if (!ParseU64(value, &v) || v < 16 || v > (1ull << 20)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
            cfg->scope_bytes = v;
        } else if (key == "trace.flush_ms") {
            uint64_t v = 0;
            if (!ParseU64(value, &v) || v > 60000) {
                *err = BadValue(line_no, key, value);
                return false;
            }
            cfg->flush_ms = static_cast<uint32_t>(v);
        } else if (key == "trace.out") {
            cfg->out = value;
        } else if (key == "trace.format") {
            const std::string v = Lower(value);
            if (v == "bin") {
                cfg->format = OutFormat::Bin;
            } else if (v == "jsonl") {
                cfg->format = OutFormat::Jsonl;
            } else if (v == "text") {
                cfg->format = OutFormat::Text;
            } else {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.block_signals") {
            if (!ParseBoolValue(value, &cfg->block_signals)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.verbose") {
            if (!ParseBoolValue(value, &cfg->verbose)) {
                *err = BadValue(line_no, key, value);
                return false;
            }
        } else if (key == "trace.max_threads") {
            uint64_t v = 0;
            if (!ParseU64(value, &v) || v < 1 || v > 64) {
                *err = BadValue(line_no, key, value);
                return false;
            }
            cfg->max_threads = (int)v;
        } else {
            *err = LineError(line_no, "unknown key '" + key + "'");
            return false;
        }
    }

    return true;
}
}  // namespace

bool LoadConfig(const char* path, Config* cfg, std::string* err) {
    if (path == nullptr || cfg == nullptr || err == nullptr) return false;

    std::ifstream in(path);
    if (!in.is_open()) {
        *err = std::string("cannot open config file '") + path +
               "': " + strerror(errno);
        return false;
    }
    return ParseConfigStream(in, cfg, err);
}

bool LoadConfigText(const char* text, Config* cfg, std::string* err) {
    if (text == nullptr || cfg == nullptr || err == nullptr) return false;
    std::istringstream in(text);
    return ParseConfigStream(in, cfg, err);
}


std::string ExpandPath(const std::string& pattern, int pid, int tid) {
    std::string out;
    out.reserve(pattern.size() + 16);
    for (size_t i = 0; i < pattern.size();) {
        if (pattern[i] == '%' && i + 1 < pattern.size()) {
            if (pattern[i + 1] == 'p') {
                out += std::to_string(pid);
                i += 2;
                continue;
            }
            if (pattern[i + 1] == 't') {
                out += std::to_string(tid);
                i += 2;
                continue;
            }
        }
        out += pattern[i];
        ++i;
    }
    return out;
}

}  // namespace qtrace
