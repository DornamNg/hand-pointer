#!/bin/bash
# Build the minimal root-free USB probe APK without Gradle.
# Usage: scripts/build_usb_probe.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
JAVA_HOME="${JAVA_HOME:-$HOME/hvrg/jdk17/Contents/Home}"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
BT="$SDK/build-tools/30.0.2"
PLATFORM="$SDK/platforms/android-30/android.jar"
OUT="$HERE/build"
KS="$HOME/.android/debug.keystore"
export PATH="$JAVA_HOME/bin:$PATH"

rm -rf "$OUT"
mkdir -p "$OUT/classes" "$OUT/gen" "$OUT/res"

echo "== aapt2 compile/link"
"$BT/aapt2" compile --dir "$HERE/res" -o "$OUT/res/res.zip"
"$BT/aapt2" link -o "$OUT/base.apk" -I "$PLATFORM" \
  --manifest "$HERE/AndroidManifest.xml" "$OUT/res/res.zip" \
  --java "$OUT/gen" --min-sdk-version 26 --target-sdk-version 30

echo "== javac"
javac -source 1.8 -target 1.8 -encoding UTF-8 -Xlint:-options \
  -bootclasspath "$PLATFORM" -d "$OUT/classes" \
  $(find "$HERE/src" "$OUT/gen" -name '*.java')

echo "== d8"
"$BT/d8" --lib "$PLATFORM" --min-api 26 --output "$OUT" $(find "$OUT/classes" -name '*.class')

echo "== package"
cp "$OUT/base.apk" "$OUT/unsigned.apk"
(cd "$OUT" && zip -q -j unsigned.apk classes.dex)
"$BT/zipalign" -f 4 "$OUT/unsigned.apk" "$OUT/aligned.apk"

if [ ! -f "$KS" ]; then
  echo "== generate debug keystore"
  mkdir -p "$(dirname "$KS")"
  keytool -genkeypair -keystore "$KS" -storepass android -keypass android -alias androiddebugkey \
    -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi

echo "== sign"
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android \
  --ks-key-alias androiddebugkey --out "$HERE/usb-probe.apk" "$OUT/aligned.apk"
"$BT/apksigner" verify --verbose "$HERE/usb-probe.apk" | head -5
ls -l "$HERE/usb-probe.apk"
