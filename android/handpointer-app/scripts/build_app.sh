#!/bin/bash
# Build the hand-pointer P1-6 APK without Gradle.
# Usage: scripts/build_app.sh [--skip-native]
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
JAVA_HOME="${JAVA_HOME:-$HOME/hvrg/jdk17/Contents/Home}"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
NDK="${ANDROID_NDK_HOME:-$HOME/Library/Android/sdk/ndk/android-ndk-r26d}"
BT="$SDK/build-tools/30.0.2"
PLATFORM="$SDK/platforms/android-30/android.jar"
OUT="$HERE/build"
NATIVE_BUILD="${HP_NATIVE_BUILD:-$HOME/hvrg/build/hp-android-app}"
BACKEND="$REPO/third_party/mediapipe-src/bazel-bin/hvr_backend/hvr_mediapipe_hand_backend.so"
KS="$HOME/.android/debug.keystore"
SKIP_NATIVE=0
if [ "${1:-}" = "--skip-native" ]; then SKIP_NATIVE=1; fi
export PATH="$JAVA_HOME/bin:$PATH"

if [ "$SKIP_NATIVE" = "0" ]; then
  echo "== cmake native (handpointer_jni)"
  if [ ! -f "$NATIVE_BUILD/CMakeCache.txt" ]; then
    cmake -S "$REPO" -B "$NATIVE_BUILD" \
      -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
      -DANDROID_ABI=arm64-v8a \
      -DANDROID_PLATFORM=android-26 \
      -DANDROID_STL=c++_shared \
      -DCMAKE_BUILD_TYPE=Release \
      -DHAND_POINTER_ANDROID_JNI=ON \
      -DMEDIAPIPE_BACKEND_LIBRARY="$BACKEND"
  fi
  cmake --build "$NATIVE_BUILD" --target handpointer_jni -j 8
fi
JNI_SO="$NATIVE_BUILD/libhandpointer_jni.so"
[ -f "$JNI_SO" ] || { echo "missing $JNI_SO"; exit 1; }

echo "== stage assets / libs"
rm -rf "$OUT"
mkdir -p "$OUT/classes" "$OUT/gen" "$OUT/res" "$OUT/assets" "$OUT/pkg/lib/arm64-v8a"
cp "$REPO/models/hand_landmarker.task" "$OUT/assets/"
cp "$REPO/dataset/calibration/calibration.bin" "$OUT/assets/"
cp "$JNI_SO" "$OUT/pkg/lib/arm64-v8a/libhandpointer_jni.so"
cp "$BACKEND" "$OUT/pkg/lib/arm64-v8a/libhvr_mediapipe_hand_backend.so"
cp "$HERE/libs/arm64-v8a/libopencv_java4.so" "$OUT/pkg/lib/arm64-v8a/"
cp "$HERE/libs/arm64-v8a/libc++_shared.so" "$OUT/pkg/lib/arm64-v8a/"

echo "== aapt2 compile/link"
"$BT/aapt2" compile --dir "$HERE/res" -o "$OUT/res/res.zip"
"$BT/aapt2" link -o "$OUT/base.apk" -I "$PLATFORM" \
  --manifest "$HERE/AndroidManifest.xml" "$OUT/res/res.zip" \
  -A "$OUT/assets" \
  --java "$OUT/gen" --min-sdk-version 26 --target-sdk-version 30

echo "== javac"
javac --release 8 -encoding UTF-8 -Xlint:-options \
  -classpath "$PLATFORM" -d "$OUT/classes" \
  $(find "$HERE/src" "$OUT/gen" -name '*.java')

echo "== d8"
"$BT/d8" --lib "$PLATFORM" --min-api 26 --output "$OUT" $(find "$OUT/classes" -name '*.class')

echo "== package"
cp "$OUT/base.apk" "$OUT/unsigned.apk"
(cd "$OUT" && zip -q -j unsigned.apk classes.dex)
(cd "$OUT/pkg" && zip -q -r "$OUT/unsigned.apk" lib)
"$BT/zipalign" -f 4 "$OUT/unsigned.apk" "$OUT/aligned.apk"

if [ ! -f "$KS" ]; then
  echo "== generate debug keystore"
  mkdir -p "$(dirname "$KS")"
  keytool -genkeypair -keystore "$KS" -storepass android -keypass android -alias androiddebugkey \
    -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi

echo "== sign"
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android \
  --ks-key-alias androiddebugkey --out "$HERE/hand-pointer-app.apk" "$OUT/aligned.apk"
"$BT/apksigner" verify --verbose "$HERE/hand-pointer-app.apk" | head -5
ls -lh "$HERE/hand-pointer-app.apk"
