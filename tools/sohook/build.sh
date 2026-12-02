#!/usr/bin/env bash
# Builds the host patcher and the ARM64 test payload/probe with the project's NDK.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
sdk="${ANDROID_HOME:-$HOME/Android/Sdk}"
ndk="${SOHOOK_NDK:-$sdk/ndk/29.0.14206865}"
cmake_dir="${SOHOOK_CMAKE:-$sdk/cmake/4.1.2}"
cmake="$cmake_dir/bin/cmake"
ninja="$cmake_dir/bin/ninja"

"$cmake" -S "$here" -B "$here/.build-host" -G Ninja -DCMAKE_BUILD_TYPE=Release
"$cmake" --build "$here/.build-host"

"$cmake" -S "$here/test" -B "$here/.build-test" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
    -DCMAKE_MAKE_PROGRAM="$ninja" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 -DANDROID_STL=none
"$cmake" --build "$here/.build-test"

echo
echo "  $here/.build-host/sohook"
echo "  $here/.build-test/libtarget.so       (segments packed, no code cave)"
echo "  $here/.build-test/libtarget_pad.so   (separate-code: page padding after .text)"
echo "  $here/.build-test/sohook-probe"
echo
echo "  device run: bash $here/test/run-matrix.sh [serial]"
