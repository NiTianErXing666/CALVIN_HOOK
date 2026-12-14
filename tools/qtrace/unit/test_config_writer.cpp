// Host unit test for config parsing and writer output formats.
// Build: g++ -std=c++17 -O2 -Wall -Wextra -I device device/config.cpp
//            device/writer.cpp unit/test_config_writer.cpp -o /tmp/test_cw

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "config.h"
#include "writer.h"

namespace {

bool Contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

void WriteFile(const char* path, const char* body) {
    FILE* f = fopen(path, "w");
    assert(f != nullptr);
    const size_t len = strlen(body);
    assert(fwrite(body, 1, len, f) == len);
    fclose(f);
}

std::vector<std::string> ReadLines(const char* path) {
    std::vector<std::string> lines;
    std::ifstream in(path);
    assert(in.is_open());
    std::string line;
    while (std::getline(in, line)) lines.push_back(line);
    return lines;
}

void ExpectBadConfig(const char* body) {
    const char* path = "/tmp/qtrace-test-bad.cfg";
    WriteFile(path, body);
    qtrace::Config cfg;
    std::string err;
    const bool ok = qtrace::LoadConfig(path, &cfg, &err);
    assert(!ok);
    assert(!err.empty());
    printf("ok: rejected bad config (%s)\n", err.c_str());
}

void TestConfig() {
    const char* path = "/tmp/qtrace-test.cfg";
    WriteFile(path,
              "# qtrace host unit test config\n"
              "\n"
              "target.module = libfoo.so\n"
              "target.symbol = Java_com_example_Foo_bar\n"
              "target.addr = 0x7f00001234\n"
              "target.offset = 0x10000\n"
              "target.sig = (JLjava/lang/String;I)J\n"
              "\n"
              "trace.modules = libfoo.so,libbar.so\n"
              "trace.regs = all\n"
              "trace.mem = rw\n"
              "trace.strings = off\n"
              "trace.symbols = on\n"
              "trace.asm = off\n"
              "trace.calls = off\n"
              "trace.syscalls = on\n"
              "trace.calls_only = on\n"
              "trace.fp = true\n"
              "trace.max_insns = 1234\n"
              "trace.max_mem = 0x1000\n"
              "trace.out = /tmp/qtrace-%p-%t.jsonl\n"
              "trace.format = text\n"
              "trace.scope = function\n"
              "trace.scope_bytes = 0x200\n"
              "trace.block_signals = 1\n"
              "trace.verbose = on\n"
              "trace.max_threads = 16\n");

    qtrace::Config cfg;
    std::string err;
    const bool ok = qtrace::LoadConfig(path, &cfg, &err);
    if (!ok) printf("LoadConfig failed: %s\n", err.c_str());
    assert(ok);
    assert(err.empty());

    assert(cfg.module == "libfoo.so");
    assert(cfg.symbol == "Java_com_example_Foo_bar");
    assert(cfg.addr == 0x7f00001234ULL);
    assert(cfg.have_addr);
    assert(cfg.offset == 0x10000ULL);
    assert(cfg.have_offset);
    assert(cfg.signature == "(JLjava/lang/String;I)J");
    assert(cfg.extra_modules == "libfoo.so,libbar.so");
    assert(cfg.regs == qtrace::RegsMode::All);
    assert(cfg.mem == qtrace::MemMode::ReadWrite);
    assert(cfg.strings == false);
    assert(cfg.symbols == true);
    assert(cfg.asm_text == false);
    assert(cfg.calls == false);
    assert(cfg.syscalls == true);
    assert(cfg.calls_only == true);
    assert(cfg.fp == true);
    assert(cfg.max_insns == 1234);
    assert(cfg.max_mem == 0x1000);
    assert(cfg.out == "/tmp/qtrace-%p-%t.jsonl");
    assert(cfg.format == qtrace::OutFormat::Text);
    assert(cfg.scope_function);
    assert(cfg.scope_bytes == 0x200);
    assert(cfg.block_signals == true);
    assert(cfg.verbose == true);
    assert(cfg.max_threads == 16);
    printf("ok: config fields\n");

    // Defaults: instruction trace with module+offset, disassembly and changed
    // registers only. Memory, string probing and symbol lookup cost extra.
    {
        qtrace::Config d;
        assert(!d.scope_function);
        assert(d.scope_bytes == 0x400);
        assert(d.mem == qtrace::MemMode::None);
        assert(!d.strings);
        assert(!d.symbols);
        assert(d.asm_text);
        assert(d.calls && !d.syscalls && !d.calls_only);
        ExpectBadConfig("trace.scope = bogus\n");
        ExpectBadConfig("trace.scope_bytes = 4\n");  // below the 16-byte minimum
        ExpectBadConfig("trace.symbols = maybe\n");
        ExpectBadConfig("trace.asm = 2\n");
        ExpectBadConfig("trace.calls = maybe\n");
        ExpectBadConfig("trace.syscalls = 2\n");
        ExpectBadConfig("trace.calls_only = x\n");
    }

    assert(qtrace::ExpandPath("%p-%t", 123, 456) == "123-456");
    assert(qtrace::ExpandPath("/x/%p/%q/%t", 123, 456) == "/x/123/%q/456");
    assert(qtrace::ExpandPath("plain", 1, 2) == "plain");
    printf("ok: ExpandPath\n");

    std::string missing_err;
    qtrace::Config missing_cfg;
    assert(!qtrace::LoadConfig("/tmp/qtrace-no-such-file-xyz.cfg", &missing_cfg,
                               &missing_err));
    assert(!missing_err.empty());
    printf("ok: missing file rejected (%s)\n", missing_err.c_str());

    ExpectBadConfig("target.module = libfoo.so\nbogus.key = 1\n");
    ExpectBadConfig("trace.mem = readwrite\n");
    ExpectBadConfig("target.module libfoo.so\n");
    ExpectBadConfig("trace.max_threads = 0\n");
    ExpectBadConfig(" = value\n");
}

void TestJsonl() {
    qtrace::Config cfg;
    cfg.out = "/tmp/qtrace-test.jsonl";
    cfg.format = qtrace::OutFormat::Jsonl;

    {
        qtrace::Writer w;
        std::string err;
        assert(w.Open(cfg, 123, 456, &err));
        w.Meta("libfoo.so", "0x7f00001234 Java_com_example_Foo_bar",
               "(JLjava/lang/String;)I", "libfoo.so,libbar.so");

        qtrace::RegChange chg;
        chg.reg = 0;
        chg.before = 0x1;
        chg.after = 0x2;
        w.Insn(1, 0x7f00001234ULL, "Java_com_example_Foo_bar+0x0",
               "mov x0, x1", &chg, 1, true, false);

        qtrace::MemAccRec m;
        m.write = false;
        m.addr = 0x7ff000;
        m.size = 8;
        m.value = 0x41424344;
        snprintf(m.text, sizeof(m.text), "ABCD");
        m.has_text = true;
        w.Mem(2, m);

        qtrace::CallArg args[2];
        args[0].value = 0x1122;
        args[1].value = 0;
        snprintf(args[1].text, sizeof(args[1].text), "say \"hi\" \\ done");
        args[1].has_text = true;
        w.Call(3, 0x7f00001238ULL, 0x7ff100, "memcpy", args, 2);

        uint64_t q0[2] = {0x1122334455667788ULL, 0xaabbccddeeff0011ULL};
        w.Ret(4, 0x7f0000123cULL, 0x2a, true, q0, "oi \"quoted\"");

        w.End("return", 1234, 0x2a, "done \"nested\"");
    }

    const std::vector<std::string> lines = ReadLines("/tmp/qtrace-test.jsonl");
    assert(lines.size() == 6);
    for (const std::string& line : lines) {
        assert(!line.empty());
        assert(line.front() == '{');
        assert(line.back() == '}');
        assert(!Contains(line, ",}"));
        assert(!Contains(line, ",]"));
    }

    assert(Contains(lines[0], "\"k\":\"meta\""));
    assert(Contains(lines[0], "\"v\":2"));
    assert(Contains(lines[0], "\"pid\":123"));
    assert(Contains(lines[0], "\"tid\":456"));
    assert(Contains(lines[0], "\"module\":\"libfoo.so\""));
    assert(Contains(lines[0], "\"sig\":\"(JLjava/lang/String;)I\""));
    assert(Contains(lines[0], "\"modules\":\"libfoo.so,libbar.so\""));
    assert(Contains(lines[0], "\"base\":0"));
    assert(Contains(lines[0], "\"target_off\":0"));

    assert(Contains(lines[1], "\"k\":\"insn\""));
    assert(Contains(lines[1], "\"n\":1"));
    assert(Contains(lines[1], "\"pc\":\"0x7f00001234\""));
    assert(Contains(lines[1], R"("call":true)"));
    assert(!Contains(lines[1], R"("ret":true)"));
    assert(Contains(lines[1], R"("chg":{"x0":["0x1","0x2"]})"));

    assert(Contains(lines[2], "\"k\":\"mem\""));
    assert(Contains(lines[2], "\"op\":\"r\""));
    assert(Contains(lines[2], "\"addr\":\"0x7ff000\""));
    assert(Contains(lines[2], "\"sz\":8"));
    assert(Contains(lines[2], "\"val\":\"0x41424344\""));
    assert(Contains(lines[2], R"("str":"ABCD")"));

    assert(Contains(lines[3], "\"k\":\"call\""));
    assert(Contains(lines[3], "\"tgt\":\"0x7ff100\""));
    assert(Contains(lines[3], "\"sym\":\"memcpy\""));
    assert(Contains(lines[3], R"("args":{"x0":"0x1122","x1":"0x0"})"));
    assert(Contains(lines[3], R"("strs":{"x1":"say \"hi\" \\ done"})"));

    assert(Contains(lines[4], "\"k\":\"ret\""));
    assert(Contains(lines[4], "\"x0\":\"0x2a\""));
    assert(Contains(lines[4],
                    R"("q0":"0xaabbccddeeff00111122334455667788")"));
    assert(Contains(lines[4], R"("str":"oi \"quoted\"")"));

    assert(Contains(lines[5], "\"k\":\"end\""));
    assert(Contains(lines[5], "\"reason\":\"return\""));
    assert(Contains(lines[5], "\"insns\":1234"));
    assert(Contains(lines[5], "\"ret\":\"0x2a\""));
    assert(Contains(lines[5], R"("str":"done \"nested\"")"));
    printf("ok: jsonl records\n");
}

void TestText() {
    qtrace::Config cfg;
    cfg.out = "/tmp/qtrace-test.txt";
    cfg.format = qtrace::OutFormat::Text;

    {
        qtrace::Writer w;
        std::string err;
        assert(w.Open(cfg, 123, 456, &err));
        w.Meta("libfoo.so", "Java_com_example_Foo_bar",
               "(JLjava/lang/String;)I", "libfoo.so");

        qtrace::RegChange chg;
        chg.reg = 0;
        chg.before = 0x1;
        chg.after = 0x2;
        w.Insn(1, 0x7f00001234ULL, "foo+0x4", "insn mov x0, x1", &chg, 1,
               false, false);

        qtrace::CallArg args[1];
        args[0].value = 0;
        snprintf(args[0].text, sizeof(args[0].text), "hello");
        args[0].has_text = true;
        w.Call(3, 0x7f00001238ULL, 0x7ff100, "memcpy", args, 1);

        w.End("return", 1234, 0x2a, nullptr);
    }

    const std::vector<std::string> lines = ReadLines("/tmp/qtrace-test.txt");
    assert(lines.size() == 4);
    assert(lines[0].rfind("# qtrace pid=123 tid=456", 0) == 0);
    assert(Contains(lines[1], "[tid 456]"));
    assert(Contains(lines[1], "#1"));
    assert(Contains(lines[1], "insn"));
    assert(Contains(lines[1], "foo+0x4"));
    assert(Contains(lines[1], "x0=0x1->0x2"));
    assert(Contains(lines[2], "call"));
    assert(Contains(lines[2], "memcpy"));
    assert(Contains(lines[2], "x0=\"hello\""));
    assert(Contains(lines[3], "end"));
    assert(Contains(lines[3], "reason=return"));
    assert(Contains(lines[3], "insns=1234"));
    printf("ok: text records\n");
}

}  // namespace

int main() {
    TestConfig();
    TestJsonl();
    TestText();
    printf("ALL TESTS PASSED\n");
    return 0;
}
