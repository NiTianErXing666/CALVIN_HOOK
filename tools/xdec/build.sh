#!/usr/bin/env bash
# Builds the vendored xdec CLI + pyxdec into tools/xdec/build/bin.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
pybind="$(python3 -c 'import pybind11; print(pybind11.get_cmake_dir())' 2>/dev/null || true)"
args=(-S "$here" -B "$here/build" -G Ninja
      -DCMAKE_BUILD_TYPE=RelWithDebInfo
      -DXDEC_BUILD_TESTS=OFF -DXDEC_BUILD_PYTHON=ON)
if [ -n "$pybind" ]; then
    args+=("-Dpybind11_DIR=$pybind")
fi
cmake "${args[@]}"
cmake --build "$here/build" --parallel "$(nproc)"
echo "xdec: $here/build/bin/xdec"
