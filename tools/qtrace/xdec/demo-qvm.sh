#!/usr/bin/env bash
# End-to-end VMP demo from the committed fixtures (no device needed):
#
#   traced VM trace -> tracedb engine -> annotated IL -> handlers.json
#   -> xdec il::Function -> C + bit-exact IL execution check.
#
# Requires a built xdec with Python bindings:  export XDEC_BIN=/path/xdec/build/bin/xdec
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/.." && pwd)"
out="${1:-$(mktemp -d)}"

xdec_bin="${XDEC_BIN:-$root/../xdec/build/bin/xdec}"
if [ ! -x "$xdec_bin" ]; then
    echo "xdec not found at $xdec_bin (set XDEC_BIN)" >&2
    exit 1
fi
export XDEC_BIN="$xdec_bin"

trace="$root/traces/qvm-native.bin"
image="$root/traces/qvm-libqtarget.so"
entry=$(cd "$root" && python3 -c "
import sys; sys.path.insert(0, 'xdec'); import qtrace_ir
from pathlib import Path
m, _ = qtrace_ir.parse_qtrb(Path('$trace'))
print(hex(m['target_off']))")

echo "== 1. QTRB -> xdec tracedb v6 (entry $entry)"
"$root/.build-host/qtrace" export "$trace" -o "$out/engine" --image-base 0

echo "== 2. tracedb + static IL -> annotated trace IR"
python3 "$root/xdec/qtrace_ir.py" "$trace" --image "$image" --entry "$entry" \
    --tracedb "$out/engine" -o "$out/trace.ir.json"

echo "== 3. dispatcher / handler / bytecode recovery"
python3 "$root/xdec/vmp_handlers.py" "$out/trace.ir.json" -o "$out/handlers.json"

echo "== 4. lift to xdec IL, decompile, verify"
python3 "$root/xdec/lift_qvm.py" --handlers "$out/handlers.json" \
    --ir "$out/trace.ir.json" -o "$out/vm.c"

echo
echo "recovered C ($out/vm.c):"
sed 's/^/    /' "$out/vm.c"
