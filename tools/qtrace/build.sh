#!/usr/bin/env bash
# Builds libqtrace.so (Android arm64), the device self-test and the host CLI.
#
# QBDI must be built first; by default this looks for ../QBDI from the repo root
# (i.e. <workspace>/QBDI). Override with QBDI_ROOT=/path/to/QBDI.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
sdk="${ANDROID_HOME:-$HOME/Android/Sdk}"
ndk="${ANDROID_NDK_HOME:-$sdk/ndk/29.0.14206865}"
cmake_dir="${SOHOOK_CMAKE:-$sdk/cmake/4.1.2}"
cmake="$cmake_dir/bin/cmake"
ninja="$cmake_dir/bin/ninja"

export QBDI_ROOT="${QBDI_ROOT:-$here/../../../QBDI}"
if [ ! -f "$QBDI_ROOT/build-android/libQBDI.a" ]; then
    echo "QBDI not built: missing $QBDI_ROOT/build-android/libQBDI.a" >&2
    echo "build it with: (cd QBDI/build-android && NDK_PATH=... sh ../cmake/config/config-android-aarch64.sh && ninja)" >&2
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
    -DCMAKE_BUILD_TYPE=RelWithDebInfo -DQBDI_ROOT="$QBDI_ROOT"
"$cmake" --build "$here/.build-device"

"$cmake" -S "$here/test" -B "$here/.build-test" -G Ninja "${toolchain[@]}" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo
"$cmake" --build "$here/.build-test"

# JNI self-test artifacts (used by test/run-device.sh).
if command -v javac >/dev/null 2>&1; then
    javac -d "$here/test/jni" "$here/test/jni/JniTest.java"
    "$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" \
        --target=aarch64-linux-android30 -shared -fPIC -O2 \
        -I "$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include" \
        "$here/test/jni/jniprobe.c" -llog -ldl -o "$here/test/jni/libjniprobe.so"
else
    echo "javac not found: skipping the JNI self-test artifacts" >&2
fi

# Host CLI (no NDK dependency). The device config parser is linked in so that
# `qtrace run` validates a config before anything is pushed.
mkdir -p "$here/.build-host"
g++ -std=c++17 -O2 -Wall -Wextra -I "$here/host" -I "$here/device" \
    "$here/host/qtrace.cpp" "$here/host/tracedb_export.cpp" "$here/device/config.cpp" \
    -o "$here/.build-host/qtrace"

# Host unit tests for the pure modules.
"$here/unit/run.sh"

echo
echo "  device: $here/.build-device/libqtrace.so"
echo "  test:   $here/.build-test/libqtarget.so  $here/.build-test/qprobe"
echo "  host:   $here/.build-host/qtrace"
