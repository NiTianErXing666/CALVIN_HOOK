#!/usr/bin/env bash
# Device regression for qtrace.
#
#   bash test/run-device.sh [serial]
#
# Native part: runs the self-test probe (a normal shell process) and checks
# both the *values the probe received* and the trace records, plus the exit
# status (a crashed probe must fail the run). JNI part: injects libqtrace.so
# into com.android.settings through hook-inject and checks the jstring decode.
set -uo pipefail
cd "$(dirname "$(readlink -f "$0")")/.."

serial="${1:-}"
adb_() { adb ${serial:+-s "$serial"} "$@"; }
fail=0
pass=0

ok() { echo "  PASS $1"; pass=$((pass + 1)); }
bad() { echo "  FAIL $1"; fail=$((fail + 1)); }

check() { # name pattern file
    if grep -qF -- "$2" "$3" 2>/dev/null; then ok "$1"; else bad "$1 (missing: $2)"; fi
}

write_cfg() { # symbol sig out
    cat > /tmp/qtrace-dev.cfg <<EOF
target.module = libqtarget.so
target.symbol = $1
target.sig = $2
trace.mem = rw
trace.regs = changes
trace.strings = on
trace.fp = on
trace.out = $3
trace.format = jsonl
trace.max_insns = 200000
trace.max_mem = 100000
EOF
}

# Runs the probe and returns its combined output in $PROBE_OUT (with rc= line).
PROBE_OUT=""
run_probe() {
    local extra=${1:-}
    adb_ push /tmp/qtrace-dev.cfg /data/local/tmp/qtrace.cfg >/dev/null
    adb_ shell "rm -f /data/local/tmp/qtrace-dev.jsonl"
    PROBE_OUT=$(adb_ shell "cd /data/local/tmp && ./qprobe /data/local/tmp/libqtarget.so /data/local/tmp/libqtrace.so /data/local/tmp/qtrace.cfg $extra; echo rc=\$?")
}

probe_ok() { # name expected-line
    local name=$1 expect=$2
    local rc
    rc=$(printf '%s\n' "$PROBE_OUT" | sed -n 's/^rc=//p' | tr -d '\r')
    if [ "$rc" != "0" ]; then
        bad "$name: probe exit $rc"
        return 1
    fi
    if printf '%s\n' "$PROBE_OUT" | grep -qF -- "$expect"; then
        ok "$name: $expect"
    else
        bad "$name: missing '$expect'"
    fi
    return 0
}

echo "== push =="
adb_ push .build-device/libqtrace.so /data/local/tmp/libqtrace.so >/dev/null || exit 1
adb_ push .build-test/libqtarget.so /data/local/tmp/libqtarget.so >/dev/null || exit 1
adb_ push .build-test/qprobe /data/local/tmp/qprobe >/dev/null || exit 1
adb_ shell chmod 755 /data/local/tmp/qprobe

run_native() { # symbol sig name expect *patterns
    local sym=$1 sig=$2 name=$3 expect=$4
    shift 4
    write_cfg "$sym" "$sig" /data/local/tmp/qtrace-dev.jsonl
    run_probe
    echo "== $name =="
    probe_ok "$name" "$expect"
    adb_ shell "cat /data/local/tmp/qtrace-dev.jsonl" > "/tmp/qtrace-$name.jsonl" 2>/dev/null
    if [ ! -s "/tmp/qtrace-$name.jsonl" ]; then
        bad "$name (no trace)"
        return
    fi
    if grep -q '"insns":0' "/tmp/qtrace-$name.jsonl"; then
        bad "$name (insns=0: VM never ran)"
    fi
    for pat in "$@"; do check "$name: $pat" "$pat" "/tmp/qtrace-$name.jsonl"; done
}

run_native t_add "" t_add "t_add(20,22)=42" '"x0":"0x2a"' '"k":"end"'
run_native t_mem "" t_mem "t_mem(5)=5 v=12" '"op":"r"' '"op":"w"' '"val":"0x5"'
run_native t_bl "" t_bl "t_bl(20)=61" '"k":"call"' '"tgt":"0x'
run_native t_fp "" t_fp "t_fp(1.5,2)=3.000000" '"q0":"0x00000000000000004008000000000000"'
run_native t_str "" t_str "t_str()=hello from t_str" 'hello from t_str'
run_native t_strlen "" t_strlen "t_strlen(abcd)=4" '"k":"call"'
run_native t_rec "" t_rec "t_rec(4)=10" '"ret":"0xa"'
run_native t_bigframe "" t_bigframe "t_bigframe(1)=102" '"ret":"0x66"'
run_native t_callstr "" t_callstr "t_callstr()=104" '"strs":{"x0":"\"hello-bl\""'
run_native t_callstr2 "" t_callstr2 "t_callstr2()=110" '"strs":{"x0":"\"dyn-str\""'

echo "== binary format =="
cat > /tmp/qtrace-bin.cfg <<EOF
target.module = libqtarget.so
target.symbol = t_bigframe
target.sig =
trace.mem = rw
trace.regs = changes
trace.strings = on
trace.fp = off
trace.format = bin
trace.out = /data/local/tmp/qtrace-demo.bin
trace.max_insns = 200000
EOF
adb_ push /tmp/qtrace-bin.cfg /data/local/tmp/qtrace.cfg >/dev/null
adb_ shell "rm -f /data/local/tmp/qtrace-demo.bin"
PROBE_OUT=$(adb_ shell "cd /data/local/tmp && ./qprobe /data/local/tmp/libqtarget.so /data/local/tmp/libqtrace.so /data/local/tmp/qtrace.cfg; echo rc=\$?")
probe_ok "bin" "t_bigframe(1)=102"
adb_ shell "cat /data/local/tmp/qtrace-demo.bin" > /tmp/qtrace-demo.bin 2>/dev/null
if head -c 4 /tmp/qtrace-demo.bin | grep -q "QTRB"; then ok "bin: magic"; else bad "bin: magic"; fi
bsize=$(wc -c < /tmp/qtrace-demo.bin | tr -d ' ')
if [ "${bsize:-0}" -gt 1000 ] && [ "${bsize:-0}" -lt 400000 ]; then ok "bin: size ${bsize}B"; else bad "bin: size ${bsize}B"; fi
.build-host/qtrace show /tmp/qtrace-demo.bin --jsonl > /tmp/qtrace-demo.jsonl
check "bin: insn records" '"k":"insn"' /tmp/qtrace-demo.jsonl
check "bin: return value" '"ret":"0x66"' /tmp/qtrace-demo.jsonl

# The META module_base must be the load bias, so target_off equals the ELF
# vaddr of t_bigframe. With p_align 0x4000 the R and RX segments share file
# page 0; attributing the RX mapping to the first segment shifts base by one
# page and every tracedb row offset with it.
off_hex=$(.build-host/qtrace show /tmp/qtrace-demo.bin 2>/dev/null |
          sed -n 's/.* off=\(0x[0-9a-f]*\).*/\1/p' | head -1)
sym_hex=$(nm -D --defined-only .build-test/libqtarget.so 2>/dev/null |
          awk '$3 == "t_bigframe" { print "0x" $1 }')
if [ -n "$off_hex" ] && [ -n "$sym_hex" ] &&
   [ "$((off_hex))" -eq "$((sym_hex))" ]; then
    ok "bin: target offset $off_hex is the ELF vaddr"
else
    bad "bin: target offset $off_hex != ELF vaddr $sym_hex"
fi

echo "== pull (exec-out, byte-identical) =="
rm -rf /tmp/qtrace-pull
mkdir -p /tmp/qtrace-pull
if .build-host/qtrace pull ${serial:+--device "$serial"} --dir /data/local/tmp \
        --prefix qtrace-demo -o /tmp/qtrace-pull >/tmp/qtrace-pull.log 2>&1; then
    if cmp -s /tmp/qtrace-pull/qtrace-demo.bin /tmp/qtrace-demo.bin; then
        ok "pull: fetched trace is byte-identical"
    else
        bad "pull: fetched trace differs from the device copy"
    fi
else
    bad "pull: command failed"
    sed 's/^/    /' /tmp/qtrace-pull.log
fi

echo "== block granularity + memory (mem_pc) =="
cat > /tmp/qtrace-blockmem.cfg <<EOF
target.module = libqtarget.so
target.symbol = vm_run
target.sig =
trace.granularity = block
trace.mem = rw
trace.repeat = 1
trace.regs = none
trace.strings = off
trace.format = bin
trace.out = /data/local/tmp/qtrace-blockmem.bin
trace.max_insns = 200000
EOF
adb_ push /tmp/qtrace-blockmem.cfg /data/local/tmp/qtrace.cfg >/dev/null
adb_ shell "rm -f /data/local/tmp/qtrace-blockmem.bin"
PROBE_OUT=$(adb_ shell "cd /data/local/tmp && ./qprobe /data/local/tmp/libqtarget.so /data/local/tmp/libqtrace.so /data/local/tmp/qtrace.cfg vm; echo rc=\$?")
probe_ok "blockmem" "vm="
adb_ shell "cat /data/local/tmp/qtrace-blockmem.bin" > /tmp/qtrace-blockmem.bin 2>/dev/null
if [ -s /tmp/qtrace-blockmem.bin ]; then
    .build-host/qtrace show /tmp/qtrace-blockmem.bin --jsonl > /tmp/qtrace-blockmem.jsonl
    check "blockmem: block records" '"k":"block"' /tmp/qtrace-blockmem.jsonl
    check "blockmem: mem_pc records" '"k":"mem_pc"' /tmp/qtrace-blockmem.jsonl
    if command -v python3 >/dev/null 2>&1; then
        memn=$(python3 - /tmp/qtrace-blockmem.jsonl 2>/tmp/qtrace-blockmem.err <<'PY'
import json, sys
recs = [json.loads(line) for line in open(sys.argv[1]) if line.strip()]
blocks = [(int(r["pc"], 16), int(r["end"], 16))
          for r in recs if r.get("k") == "block"]
mems = [r for r in recs if r.get("k") == "mem_pc"]
assert mems, "no mem_pc record"
outside = [m["pc"] for m in mems
           if not any(a <= int(m["pc"], 16) < b for a, b in blocks)]
assert not outside, "mem_pc outside every recorded block: %s" % outside[:3]
meta = next(r for r in recs if r.get("k") == "meta")
base, tramp = int(meta["base"], 16), int(meta["tramp"], 16)
foreign = [m["pc"] for m in mems
           if not (int(m["pc"], 16) >= base or tramp <= int(m["pc"], 16) < tramp + 64)]
assert not foreign, "mem_pc outside the instrumented module: %s" % foreign[:3]
print(len(mems))
PY
        ) && ok "blockmem: $memn mem_pc records all inside instrumented blocks" \
           || { bad "blockmem: mem_pc pc range check"; sed 's/^/    /' /tmp/qtrace-blockmem.err; }
    else
        bad "blockmem: python3 missing, cannot check the pc ranges"
    fi
else
    bad "blockmem (no trace)"
fi

echo "== budget (max_bytes = 1 MiB) =="
cat > /tmp/qtrace-budget.cfg <<EOF
target.module = libqtarget.so
target.symbol = t_add
target.sig =
trace.mem = none
trace.regs = none
trace.strings = off
trace.format = bin
trace.out = /data/local/tmp/qtrace-budget.bin
trace.max_bytes = 1048576
EOF
adb_ push /tmp/qtrace-budget.cfg /data/local/tmp/qtrace.cfg >/dev/null
adb_ shell "rm -f /data/local/tmp/qtrace-budget.bin"
PROBE_OUT=$(adb_ shell "cd /data/local/tmp && ./qprobe /data/local/tmp/libqtarget.so /data/local/tmp/libqtrace.so /data/local/tmp/qtrace.cfg loop; echo rc=\$?")
probe_ok "budget" "loop sum 40000"
adb_ shell "cat /data/local/tmp/qtrace-budget.bin" > /tmp/qtrace-budget.bin 2>/dev/null
bsize=$(wc -c < /tmp/qtrace-budget.bin | tr -d ' ')
if [ "${bsize:-0}" -le 1048640 ]; then ok "budget: size ${bsize}B <= 1 MiB"; else bad "budget: size ${bsize}B > 1 MiB"; fi
.build-host/qtrace show /tmp/qtrace-budget.bin --jsonl > /tmp/qtrace-budget.jsonl
check "budget: truncation marker" '"k":"truncated"' /tmp/qtrace-budget.jsonl

echo "== multithread =="
adb_ shell "rm -f /data/local/tmp/qtrace-*.jsonl"
write_cfg t_add "" "/data/local/tmp/qtrace-%p-%t.jsonl"
run_probe mt
probe_ok mt "mt sums 210 210"
nfiles=$(adb_ shell "ls /data/local/tmp/qtrace-*.jsonl 2>/dev/null | wc -l" | tr -d '\r')
if [ "${nfiles:-0}" -ge 2 ]; then ok "mt: per-thread trace files ($nfiles)"; else bad "mt: expected >=2 trace files, got $nfiles"; fi

echo "== jni (com.android.settings) =="
pkg=com.android.settings
inject=../../app/src/main/cpp/injector/.build/hook-inject
out=/data/user/0/$pkg/cache/qtrace-dev.bin
if [ ! -x "$inject" ]; then
    bad "jni: $inject is missing (build the injector first)"
else
adb_ push "$inject" /data/local/tmp/hook-inject >/dev/null || bad "jni: cannot push the injector"
adb_ shell "su -c 'am force-stop $pkg'" >/dev/null 2>&1
adb_ shell "su -c 'rm -f $out'" >/dev/null 2>&1
adb_ shell "logcat -c"
adb_ shell "su -c '/data/local/tmp/hook-inject -f $pkg -w 8 -l /data/local/tmp/libqtrace.so -e qtrace_jni_selftest -A $out'" >/tmp/qtrace-inject.log 2>&1
if adb_ logcat -d -s qtrace 2>/dev/null | grep -q "probe returned 51"; then
    ok "jni: probe returned 51"
else
    bad "jni: probe did not return 51"
fi
adb_ shell "su -c 'cat $out'" > /tmp/qtrace-jni.bin 2>/dev/null
.build-host/qtrace show /tmp/qtrace-jni.bin --jsonl > /tmp/qtrace-jni.jsonl 2>/dev/null
if [ -s /tmp/qtrace-jni.jsonl ]; then
    check "jni: record" '"k":"jni"' /tmp/qtrace-jni.jsonl
    check "jni: jstring" 'hello jni' /tmp/qtrace-jni.jsonl
    check "jni: return" '"k":"jniret"' /tmp/qtrace-jni.jsonl
    check "jni: loads" '"k":"insn"' /tmp/qtrace-jni.jsonl
else
    bad "jni (no trace; inject log follows)"
    sed 's/^/    /' /tmp/qtrace-inject.log
fi
fi

echo
echo "passed $pass, failed $fail"
[ "$fail" -eq 0 ]
