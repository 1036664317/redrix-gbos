#!/bin/bash
# Reproducible zero-Gradle builder for RedrixConvertibleOverlay.apk (360° Auto-Rotate RRO).
# Works identically on local LXC host and GitHub Actions ($ANDROID_HOME).
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_APK="${1:-$DIR/RedrixConvertibleOverlay.apk}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if [[ -n "${ANDROID_HOME:-}" && -d "$ANDROID_HOME/build-tools" ]]; then
  BT_DIR="$(ls -d "$ANDROID_HOME"/build-tools/* | sort -V | tail -n 1)"
  AAPT2="$BT_DIR/aapt2"
  ZIPALIGN="$BT_DIR/zipalign"
  APKSIGNER="$BT_DIR/apksigner"
  ANDROID_JAR="$(ls "$ANDROID_HOME"/platforms/android-*/android.jar | sort -V | tail -n 1)"
  KEYTOOL="$(command -v keytool)"
else
  AAPT2="/root/evo_cnb/out/host/linux-x86/bin/aapt2"
  ZIPALIGN="/root/evo_cnb/out/host/linux-x86/bin/zipalign"
  APKSIGNER="/root/evo_cnb/out/host/linux-x86/bin/apksigner"
  ANDROID_JAR="/root/evo_cnb/prebuilts/sdk/35/public/android.jar"
  KEYTOOL="/root/evo_cnb/prebuilts/jdk/jdk21/linux-x86/bin/keytool"
  export PATH="/root/evo_cnb/prebuilts/jdk/jdk21/linux-x86/bin:$PATH"
fi

"$AAPT2" compile --dir "$DIR/res" -o "$WORK/res.zip"
"$AAPT2" link \
  --manifest "$DIR/AndroidManifest.xml" \
  -I "$ANDROID_JAR" \
  --min-sdk-version 35 \
  --target-sdk-version 37 \
  -o "$WORK/unaligned.apk" \
  "$WORK/res.zip"

"$ZIPALIGN" -f 4 "$WORK/unaligned.apk" "$WORK/aligned.apk"

KEYSTORE="$WORK/rro.jks"
"$KEYTOOL" -genkeypair -v \
  -keystore "$KEYSTORE" \
  -storepass redrixrro -keypass redrixrro \
  -alias rro -keyalg RSA -keysize 2048 -validity 10000 \
  -dname "CN=Redrix RRO,O=Churro,C=US" >/dev/null 2>&1

"$APKSIGNER" sign \
  --v3-signing-enabled true \
  --ks "$KEYSTORE" \
  --ks-pass pass:redrixrro \
  --key-pass pass:redrixrro \
  --ks-key-alias rro \
  --out "$OUT_APK" \
  "$WORK/aligned.apk"

"$APKSIGNER" verify "$OUT_APK"
echo "[OK] Built RRO overlay: $OUT_APK"
