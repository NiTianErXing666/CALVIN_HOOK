#!/usr/bin/env bash
# Host unit tests for the pure qtrace modules.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
out="${TMPDIR:-/tmp}/qtrace-tests"
mkdir -p "$out"

CXX=${CXX:-g++}
FLAGS=(-std=c++17 -O2 -Wall -Wextra -I "$root/device")

echo "== values =="
$CXX "${FLAGS[@]}" "$root/device/values.cpp" "$here/test_values.cpp" -o "$out/test_values"
"$out/test_values"

echo "== symbols =="
$CXX "${FLAGS[@]}" "$root/device/symbols.cpp" "$here/test_symbols.cpp" -ldl -o "$out/test_symbols"
"$out/test_symbols"

echo "== jni_decode =="
$CXX "${FLAGS[@]}" "$root/device/jni_decode.cpp" "$here/test_jni_decode.cpp" -o "$out/test_jni_decode"
"$out/test_jni_decode"

echo "== binary format + budget =="
$CXX "${FLAGS[@]}" "$root/device/config.cpp" "$root/device/writer.cpp" \
    "$here/test_bin_format.cpp" -o "$out/test_bin_format"
"$out/test_bin_format"

echo "== config + writer =="
$CXX "${FLAGS[@]}" "$root/device/config.cpp" "$root/device/writer.cpp" \
    "$here/test_config_writer.cpp" -o "$out/test_config_writer"
"$out/test_config_writer"
