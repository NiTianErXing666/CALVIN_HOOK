// Host throughput benchmark for the trace writer's record path.
//
//   bench_writer [MiB] [min MB/s]
//
// Writes instruction records with 0/1/2 changed registers through the same
// code the device uses (L1 buffer -> L2 flush thread -> FILE*), to /dev/null
// so storage is not the bottleneck. The device-side ceiling is QBDI's
// callback rate, not this writer; this number shows the writer does not add
// a bottleneck of its own.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "config.h"
#include "writer.h"

namespace {

double RunShape(int nchg, uint64_t bytes) {
    qtrace::Config cfg;
    cfg.out = "/dev/null";
    cfg.format = qtrace::OutFormat::Bin;
    cfg.flush_ms = 0;

    std::string err;
    qtrace::Writer w;
    if (!w.Open(cfg, 100, 200, &err)) {
        std::fprintf(stderr, "open failed: %s\n", err.c_str());
        return 0.0;
    }
    w.Meta("libbench.so", "bench", "", "", 0x7f0000000000ull,
           0x7f0000001000ull, 0, 1);
    qtrace::SetTraceBudget(0);

    qtrace::RegChange chg[2] = {{0, 1, 2}, {31, 0, 0x7000}};
    const uint64_t rec = 23 + 17ull * nchg;
    const uint64_t count = bytes / rec;

    const auto t0 = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < count; i++) {
        w.InsnCached(i + 1, 0x7f0000000000ull + (i & 0xfff) * 4, 1,
                     2 + (i & 7), chg, nchg, (i & 15) == 0 ? 1 : 0);
    }
    w.Flush();
    const auto t1 = std::chrono::steady_clock::now();
    const double sec = std::chrono::duration<double>(t1 - t0).count();
    const double mbs = static_cast<double>(count * rec) / 1e6 / sec;

    std::printf("%d changed reg(s): %llu records x %llu B = %.2f GiB in "
                "%.3f s -> %.0f MB/s\n",
                nchg, static_cast<unsigned long long>(count),
                static_cast<unsigned long long>(rec),
                static_cast<double>(count * rec) / (1ull << 30), sec, mbs);
    return mbs;
}

}  // namespace

int main(int argc, char** argv) {
    uint64_t bytes = (1ull << 30);  // 1 GiB by default
    if (argc > 1) bytes = std::strtoull(argv[1], nullptr, 0) << 20;
    double min_mbs = 1000.0;
    if (argc > 2) min_mbs = std::atof(argv[2]);
    if (const char* env = std::getenv("QTRACE_BENCH_MIN_MBPS")) {
        min_mbs = std::atof(env);
    }

    const double a = RunShape(0, bytes);
    const double b = RunShape(1, bytes);
    const double c = RunShape(2, bytes);
    const double worst = a < b ? (a < c ? a : c) : (b < c ? b : c);
    if (worst < min_mbs) {
        std::fprintf(stderr, "FAIL: %.0f MB/s is below the %.0f MB/s target\n",
                     worst, min_mbs);
        return 1;
    }
    std::printf("PASS: worst shape %.0f MB/s >= %.0f MB/s\n", worst, min_mbs);
    return 0;
}
