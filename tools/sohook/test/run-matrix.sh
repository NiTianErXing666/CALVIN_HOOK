#!/usr/bin/env bash
# Device test matrix for sohook: patch on the host, push, run, read logcat.
# usage: run-matrix.sh [serial]
set -u
cd "$(dirname "$(readlink -f "$0")")/.."
serial="${1:-0C221FDD4002J2}"
tool=.build-host/sohook
probe=.build-test/sohook-probe
pass=0; fail=0

run() {
    local name=$1 lib=$2; shift 2
    local patch_args=() syms=()
    local seen_sep=0
    for a in "$@"; do
        if [ "$a" = "--" ]; then seen_sep=1; continue; fi
        if [ $seen_sep = 0 ]; then patch_args+=("$a"); else syms+=("$a"); fi
    done
    echo "== $name =="
    rm -f "/tmp/$name"
    local out
    out=$($tool patch "$lib" -o "/tmp/$name" "${patch_args[@]}" 2>&1)
    local expect="$1"
    expect=$(echo "$out" | grep -E "^(PASS|FAIL)|^sohook:" | tr '\n' ' ')
    local size
    size=$(echo "$out" | sed -n 's/^wrote .* (\([0-9]*\) bytes)$/\1/p')
    echo "  $expect ($size bytes)"
    adb -s "$serial" push "/tmp/$name" /data/local/tmp/libtarget.so >/dev/null
    adb -s "$serial" push $probe /data/local/tmp/sohook-probe >/dev/null
    adb -s "$serial" shell "chmod 755 /data/local/tmp/sohook-probe; logcat -c; cd /data/local/tmp && LD_LIBRARY_PATH=/data/local/tmp ./sohook-probe /data/local/tmp/libtarget.so ${syms[*]}" 2>&1 | sed 's/^/  /'
    echo "  logcat:"
    adb -s "$serial" logcat -d -s sohook 2>&1 | grep "sohook  :" | sed 's/^.*sohook  : /    /'
}

run libtarget.cpp.so .build-test/libtarget.so \
    --symbol target_add --handler target_add_hook --source test/handler.c \
    --symbol target_ret --handler target_ret_hook --source test/handler_cpp.cpp \
    -- target_add target_global target_ret

run libtarget.multi.so .build-test/libtarget.so \
    --symbol target_add --handler target_add_hook --source test/handler.c \
    --symbol target_global --handler target_global_hook --source test/handler.c \
    --symbol target_ret --return 99 \
    --symbol target_small --passthrough \
    -- target_add target_global target_ret target_small

run libtarget.pad.so .build-test/libtarget_pad.so \
    --symbol target_add --handler target_add_hook --source test/handler.c --force-tier 2 \
    --symbol target_ret --return 77 --force-tier 2 \
    --symbol target_global --handler target_global_hook --source test/handler.c --force-tier 3 \
    -- target_add target_ret target_global

run libtarget.ret.so .build-test/libtarget.so \
    --symbol target_ret --return 99 --symbol target_small --passthrough --symbol target_bl --passthrough \
    --symbol target_b --passthrough --symbol target_global --return 5 --force-tier 3 \
    -- target_ret target_small target_bl target_b target_global
