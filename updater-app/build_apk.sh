#!/bin/bash
# Zero-Gradle builder for RedrixUpdater.apk ("Googlebook 更新").
# Works identically on local LXC host (evo_cnb prebuilts) AND GitHub Actions ($ANDROID_HOME).
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_APK="${1:-$DIR/../out/RedrixUpdater.apk}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# Locate Android SDK tools (GitHub Actions $ANDROID_HOME or local AOSP host tools)
if [[ -n "${ANDROID_HOME:-}" && -d "$ANDROID_HOME/build-tools" ]]; then
  BT_DIR="$(ls -d "$ANDROID_HOME"/build-tools/* | sort -V | tail -n 1)"
  AAPT2="$BT_DIR/aapt2"
  D8="$BT_DIR/d8"
  ZIPALIGN="$BT_DIR/zipalign"
  APKSIGNER="$BT_DIR/apksigner"
  ANDROID_JAR="$(ls "$ANDROID_HOME"/platforms/android-*/android.jar | sort -V | tail -n 1)"
  JAVAC="$(command -v javac)"
  KEYTOOL="$(command -v keytool)"
else
  AAPT2="/root/evo_cnb/out/host/linux-x86/bin/aapt2"
  D8="/root/evo_cnb/out/host/linux-x86/bin/d8"
  ZIPALIGN="/root/evo_cnb/out/host/linux-x86/bin/zipalign"
  APKSIGNER="/root/evo_cnb/out/host/linux-x86/bin/apksigner"
  ANDROID_JAR="/root/evo_cnb/prebuilts/sdk/35/public/android.jar"
  JAVAC="/root/evo_cnb/prebuilts/jdk/jdk21/linux-x86/bin/javac"
  KEYTOOL="/root/evo_cnb/prebuilts/jdk/jdk21/linux-x86/bin/keytool"
  export PATH="/root/evo_cnb/prebuilts/jdk/jdk21/linux-x86/bin:$PATH"
fi

echo "=== Building RedrixUpdater.apk ==="
mkdir -p "$WORK/res_flat" "$WORK/gen" "$WORK/classes" "$WORK/dex" "$(dirname "$OUT_APK")"

"$AAPT2" compile --dir "$DIR/res" -o "$WORK/res_flat/res.zip"
"$AAPT2" link \
  --manifest "$DIR/AndroidManifest.xml" \
  -I "$ANDROID_JAR" \
  --java "$WORK/gen" \
  --min-sdk-version 35 \
  --target-sdk-version 35 \
  -o "$WORK/base.apk" \
  "$WORK/res_flat/res.zip"

"$JAVAC" --release 11 -classpath "$ANDROID_JAR" -d "$WORK/classes" \
  "$WORK/gen/org/churro/redrix/updater/R.java" \
  "$DIR/src/org/churro/redrix/updater/MainActivity.java"

"$D8" --min-api 35 --lib "$ANDROID_JAR" --output "$WORK/dex" $(find "$WORK/classes" -name '*.class')

cp "$WORK/base.apk" "$WORK/unaligned.apk"
(cd "$WORK/dex" && zip -q -u "$WORK/unaligned.apk" classes.dex)

"$ZIPALIGN" -f 4 "$WORK/unaligned.apk" "$WORK/aligned.apk"

KEYSTORE="${REDRIX_KEYSTORE:-$DIR/redrix_updater_debug.jks}"
if [[ ! -f "$KEYSTORE" ]]; then
  "$KEYTOOL" -genkeypair -v \
    -keystore "$KEYSTORE" \
    -storepass redrixota -keypass redrixota \
    -alias redrix -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Redrix OTA,O=Churro,C=US" >/dev/null 2>&1
fi

"$APKSIGNER" sign \
  --ks "$KEYSTORE" \
  --ks-pass pass:redrixota \
  --key-pass pass:redrixota \
  --ks-key-alias redrix \
  --out "$OUT_APK" \
  "$WORK/aligned.apk"

"$APKSIGNER" verify "$OUT_APK"
ls -lh "$OUT_APK"
echo "[OK] Built & signed: $OUT_APK"
