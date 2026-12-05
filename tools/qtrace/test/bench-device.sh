#!/usr/bin/env bash
# Device throughput benchmark for qtrace.
#
#   bash test/bench-device.sh [serial] [loop_iterations]
#
# Traces one call to t_spin (a long ALU + volatile load/store loop) with three
# feature sets and reports the trace rate end to end: QBDI callbacks, record
# building, buffering and writing to /data/local/tmp. Compare "default"
# (module+offset, disassembly, changed registers) with "full" (adds memory
# access logging and symbol lookup) and "no-asm" (pc + changed registers).
set -uo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."

serial="${1:-}"
iters="${2:-2000000}"
adb_() { adb ${serial:+-s "$serial"} "$@"; }

adb_ push .build-device/libqtrace.so /data/local/tmp/libqtrace.so >/dev/null || exit 1
adb_ push .build-test/libqtarget.so /data/local/tmp/libqtarget.so >/dev/null || exit 1
adb_ push .build-test/qprobe /data/local/tmp/qprobe >/dev/null || exit 1
adb_ shell chmod 755 /data/local/tmp/qprobe

cfg=/tmp/qtrace-bench.cfg
run_case() { # name extra-config-lines
    local name=$1
    shift
    cat > "$cfg" <<EOF
target.module = libqtarget.so
target.symbol = t_spin
target.sig =
trace.mem = none
trace.strings = off
trace.symbols = off
trace.asm = on
trace.regs = changes
trace.format = bin
trace.out = /data/local/tmp/qtrace-bench.bin
trace.max_insns = 4000000000
trace.max_mem = 4000000000
trace.max_bytes = 0
$*
EOF
    adb_ push "$cfg" /data/local/tmp/qtrace.cfg >/dev/null
    adb_ shell "rm -f /data/local/tmp/qtrace-bench.bin"
    local out
    out=$(adb_ shell "cd /data/local/tmp && ./qprobe /data/local/tmp/libqtarget.so /data/local/tmp/libqtrace.so /data/local/tmp/qtrace.cfg spin $iters; echo rc=\$?")
    local ms
    ms=$(printf '%s\n' "$out" | sed -n 's/.*elapsed_ms=//p' | tr -d '\r')
    if [ -z "$ms" ]; then
        echo "FAIL $name: probe failed"
        printf '%s\n' "$out" | sed 's/^/    /'
        return
    fi
    rm -rf /tmp/qtrace-bench-pull
    mkdir -p /tmp/qtrace-bench-pull
    if ! .build-host/qtrace pull ${serial:+--device "$serial"} --dir /data/local/tmp \
            --prefix qtrace-bench -o /tmp/qtrace-bench-pull >/dev/null 2>&1; then
        echo "FAIL $name: cannot pull the trace"
        return
    fi
    local size
    size=$(wc -c < /tmp/qtrace-bench-pull/qtrace-bench.bin | tr -d ' ')
    local insns
    insns=$(.build-host/qtrace show /tmp/qtrace-bench-pull/qtrace-bench.bin --jsonl 2>/dev/null |
            sed -n 's/.*"k":"end".*"insns":\([0-9][0-9]*\).*/\1/p' | tail -1)
    if [ -z "$insns" ]; then insns=0; fi
    local mbs mis
    mbs=$(awk -v b="$size" -v ms="$ms" 'BEGIN { printf "%.0f", (ms > 0 ? b / ms / 1000 : 0) }')
    mis=$(awk -v n="$insns" -v ms="$ms" 'BEGIN { printf "%.1f", (ms > 0 ? n / ms / 1000 : 0) }')
    printf '%-9s %8.1f ms  %10d B  %10d insn  %6s MB/s  %6s M insn/s\n' \
        "$name" "$ms" "$size" "$insns" "$mbs" "$mis"
}

echo "t_spin x $iters iterations ($serial)"
run_case default
run_case full     "trace.mem = rw
trace.strings = on
trace.symbols = on"
run_case no-asm   "trace.asm = off"
run_case block    "trace.granularity = block"
run_case block-1  "trace.granularity = block
trace.repeat = 1"
adb_ shell "rm -f /data/local/tmp/qtrace-bench.bin"
