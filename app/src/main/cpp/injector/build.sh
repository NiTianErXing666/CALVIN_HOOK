#!/usr/bin/env bash
# Builds hook-inject and libprobe.so with the same NDK and CMake as the app (app/build.gradle).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
sdk="${ANDROID_HOME:-$HOME/Android/Sdk}"
ndk="$sdk/ndk/29.0.14206865"
cmake_dir="$sdk/cmake/4.1.2"

"$cmake_dir/bin/cmake" -S "$here" -B "$here/.build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
    -DCMAKE_MAKE_PROGRAM="$cmake_dir/bin/ninja" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-30 -DANDROID_STL=c++_static
"$cmake_dir/bin/cmake" --build "$here/.build"

echo
echo "  $here/.build/hook-inject"
echo "  $here/.build/libprobe.so"
