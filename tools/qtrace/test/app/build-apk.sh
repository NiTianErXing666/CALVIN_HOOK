#!/usr/bin/env bash
# Builds and signs the qtrace demo APK (no Gradle).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
sdk="${ANDROID_HOME:-$HOME/Android/Sdk}"
bt="$sdk/build-tools/36.0.0"
ndk="${ANDROID_NDK_HOME:-$sdk/ndk/29.0.14206865}"
clang="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/clang"
android_jar="$sdk/platforms/android-36/android.jar"
out="$here/.build"
rm -rf "$out"
mkdir -p "$out/classes" "$out/dex" "$out/apk/lib/arm64-v8a"

javac -source 1.8 -target 1.8 -classpath "$android_jar" -d "$out/classes" \
    "$here/java/com/qtrace/demo/"*.java 2>/dev/null
"$bt/d8" --release --lib "$android_jar" --output "$out/dex" \
    "$out/classes/com/qtrace/demo/"*.class

"$clang" --target=aarch64-linux-android24 -shared -fPIC -O2 \
    -I "$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include" \
    "$here/jni/detect.c" -o "$out/apk/lib/arm64-v8a/libdetect.so"

"$bt/aapt2" link -o "$out/base.apk" -I "$android_jar" --manifest "$here/AndroidManifest.xml"
(cd "$out/dex" && zip -q "$out/base.apk" classes.dex)
(cd "$out/apk" && zip -q -r "$out/base.apk" lib)

if [ ! -f "$here/debug.keystore" ]; then
    keytool -genkeypair -keystore "$here/debug.keystore" -storepass android \
        -keypass android -alias androiddebugkey -keyalg RSA -keysize 2048 \
        -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
fi
"$bt/apksigner" sign --ks "$here/debug.keystore" --ks-pass pass:android \
    --key-pass pass:android --out "$out/qtrace-demo.apk" "$out/base.apk"
echo "$out/qtrace-demo.apk"
