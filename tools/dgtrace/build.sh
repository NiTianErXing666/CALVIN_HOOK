#!/usr/bin/env bash
# Builds libdgtrace.so for arm64-v8a.
#
#   bash tools/dgtrace/build.sh
#
# Override the toolchain with ANDROID_NDK_HOME / SOHOOK_CMAKE if needed
# (same defaults as tools/qtrace/build.sh).
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
sdk="${ANDROID_HOME:-$HOME/Android/Sdk}"
ndk="${ANDROID_NDK_HOME:-$sdk/ndk/29.0.14206865}"
cmake_dir="${SOHOOK_CMAKE:-$sdk/cmake/4.1.2}"
cmake="$cmake_dir/bin/cmake"
ninja="$cmake_dir/bin/ninja"

if [ ! -x "$cmake" ]; then
    echo "cmake not found at $cmake (set SOHOOK_CMAKE)" >&2
    exit 1
fi
if [ ! -d "$ndk" ]; then
    echo "NDK not found at $ndk (set ANDROID_NDK_HOME)" >&2
    exit 1
fi

toolchain=(
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake"
    -DCMAKE_MAKE_PROGRAM="$ninja"
    -DANDROID_ABI=arm64-v8a
    -DANDROID_PLATFORM=android-30
    -DANDROID_STL=c++_static
)

"$cmake" -S "$here" -B "$here/.build-device" -G Ninja "${toolchain[@]}" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo
"$cmake" --build "$here/.build-device"

echo
echo "  payload: $here/.build-device/libdgtrace.so"
