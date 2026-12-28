#!/bin/bash
# Pure-userspace CI/local builder that compiles all redrix native components,
# optionally patches baseline vendor_a / system_ext_a EROFS images (zero losetup/mount),
# and generates .gota + manifest.json ready for GitHub Releases!
#
# Usage:
#   bash scripts/ci_build_ota.sh \
#     --build-id 20261225-ci1 \
#     --desc "Automated redrix OTA build" \
#     --out-dir out/ci_release \
#     [--baseline-vendor /path/to/vendor_a.img.gz] \
#     [--baseline-system-ext /path/to/system_ext_a.img.gz] \
#     [--skip-trampoline]
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_ID="$(date -u +%Y%m%d-%H%M%S)"
DESC="Googlebook OS (redrix) automated OTA"
OUT_DIR="${ROOT_DIR}/out/ci_release"
BASE_VENDOR=""
BASE_SYSEXT=""
SKIP_TRAMPOLINE=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --build-id) BUILD_ID="$2"; shift 2 ;;
    --desc) DESC="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    --baseline-vendor) BASE_VENDOR="$2"; shift 2 ;;
    --baseline-system-ext) BASE_SYSEXT="$2"; shift 2 ;;
    --skip-trampoline) SKIP_TRAMPOLINE=1; shift ;;
    *) echo "[ERROR] Unknown arg: $1"; exit 1 ;;
  esac
done

mkdir -p "$OUT_DIR"

# Locate NDK clang++
find_ndk_cxx() {
  for cand in \
    "${ANDROID_NDK_HOME:-}/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android35-clang++" \
    "${ANDROID_NDK_ROOT:-}/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android35-clang++" \
    /var/cache/churro/mesa/android-ndk-*/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android35-clang++ \
    /usr/local/lib/android/sdk/ndk/*/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android35-clang++; do
    if [[ -x "$cand" ]]; then
      echo "$cand"
      return 0
    fi
  done
  return 1
}

NDK_CXX="$(find_ndk_cxx)" || { echo "[ERROR] Android NDK r28+ x86_64-linux-android35-clang++ not found!"; exit 1; }
NDK_STRIP="$(dirname "$NDK_CXX")/llvm-strip"
echo "[INFO] Using NDK C++: $NDK_CXX"

echo "=== [1/5] Compiling native C++ daemons (redrix_otad, redrix_ipu6_camd) ==="
"$NDK_CXX" -std=c++17 -O2 -Wall -Wextra -Werror \
  "$ROOT_DIR/ota/redrix_otad.cpp" -llog -pthread \
  -o "$OUT_DIR/redrix_otad"
"$NDK_STRIP" "$OUT_DIR/redrix_otad"

"$NDK_CXX" -std=c++17 -O2 -Wall \
  "$ROOT_DIR/camera/redrix_ipu6_camd.cpp" -llog -pthread \
  -o "$OUT_DIR/redrix_ipu6_camd"
"$NDK_STRIP" "$OUT_DIR/redrix_ipu6_camd"

echo "=== [2/5] Building RedrixConvertibleOverlay.apk & RedrixUpdater.apk ==="
bash "$ROOT_DIR/overlay/build_overlay.sh" "$OUT_DIR/RedrixConvertibleOverlay.apk"
bash "$ROOT_DIR/updater-app/build_apk.sh" "$OUT_DIR/RedrixUpdater.apk"

echo "=== [3/5] Building OTA-capable trampoline.kpart ==="
KPART_ARG=()
if [[ "$SKIP_TRAMPOLINE" -eq 0 ]]; then
  if [[ -f "$ROOT_DIR/out/kernel_build/linux-6.6.68/.config" ]]; then
    bash "$ROOT_DIR/scripts/build_kexec_trampoline.sh"
    (cd "$ROOT_DIR/out/kernel_build/linux-6.6.68" && make -j"$(nproc)" CC="gcc -std=gnu11" HOSTCC="gcc -std=gnu11" KCFLAGS="-Wno-error" bzImage)
    bash "$ROOT_DIR/scripts/build_kexec_trampoline.sh" --kernel "$ROOT_DIR/out/kernel_build/linux-6.6.68/arch/x86/boot/bzImage"
  else
    bash "$ROOT_DIR/scripts/build_trampoline_kernel_auto.sh"
  fi
  cp "$ROOT_DIR/out/trampoline.kpart" "$OUT_DIR/trampoline.kpart"
  KPART_ARG=(--kpart "$OUT_DIR/trampoline.kpart")
fi

# Locate erofs tools (project-churro tools/bin or system erofs-utils)
FSCK_EROFS="$(command -v fsck.erofs || echo "$ROOT_DIR/project-churro/tools/bin/fsck.erofs")"
MKFS_EROFS="$(command -v mkfs.erofs || echo "$ROOT_DIR/project-churro/tools/bin/mkfs.erofs")"
MKFS_WORKERS=()
"$MKFS_EROFS" --help 2>&1 | grep -q -- --workers && MKFS_WORKERS=(--workers="$(nproc)")

PART_ARGS=()
DELTA_ARGS=()
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

echo "=== [4/5] Patching baseline EROFS partitions (if provided) ==="
if [[ -n "$BASE_VENDOR" && -f "$BASE_VENDOR" ]]; then
  echo "[PATCH] Unpacking baseline vendor_a: $BASE_VENDOR"
  mkdir -p "$WORK/vendor_root"
  if [[ "$BASE_VENDOR" == *.gz ]]; then
    gzip -dc "$BASE_VENDOR" > "$WORK/vendor_in.img"
  else
    cp "$BASE_VENDOR" "$WORK/vendor_in.img"
  fi
  "$FSCK_EROFS" --extract="$WORK/vendor_root" --xattrs --preserve "$WORK/vendor_in.img" >/dev/null

  RC_CTX="$(getfattr -n security.selinux --only-values "$WORK/vendor_root/etc/init/redrix-camera.rc" 2>/dev/null || echo "u:object_r:vendor_configs_file:s0")"
  IDC_CTX="$(getfattr -n security.selinux --only-values "$WORK/vendor_root/usr/idc/Vendor_04f3_Product_323b.idc" 2>/dev/null || echo "u:object_r:vendor_idc_file:s0")"
  CIL_CTX="$(getfattr -n security.selinux --only-values "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil")"
  FC_CTX="$(getfattr -n security.selinux --only-values "$WORK/vendor_root/etc/selinux/vendor_file_contexts")"

  cp "$OUT_DIR/redrix_otad" "$WORK/vendor_root/bin/redrix_otad"
  chmod 0755 "$WORK/vendor_root/bin/redrix_otad"
  setfattr -n security.selinux -v "u:object_r:redrix_otad_exec:s0" "$WORK/vendor_root/bin/redrix_otad"

  cp "$OUT_DIR/redrix_ipu6_camd" "$WORK/vendor_root/bin/redrix_ipu6_camd"
  chmod 0755 "$WORK/vendor_root/bin/redrix_ipu6_camd"
  setfattr -n security.selinux -v "u:object_r:hal_camera_default_exec:s0" "$WORK/vendor_root/bin/redrix_ipu6_camd"

  cp "$ROOT_DIR/ota/redrix-ota.rc" "$WORK/vendor_root/etc/init/redrix-ota.rc"
  chmod 0644 "$WORK/vendor_root/etc/init/redrix-ota.rc"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/init/redrix-ota.rc"

  cp "$ROOT_DIR/camera/redrix-camera.rc" "$WORK/vendor_root/etc/init/redrix-camera.rc"
  chmod 0644 "$WORK/vendor_root/etc/init/redrix-camera.rc"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/init/redrix-camera.rc"

  for _tmode in light normal firm; do
    cp "$ROOT_DIR/touchpad/Vendor_04f3_Product_323b_${_tmode}.idc" "$WORK/vendor_root/usr/idc/Vendor_04f3_Product_323b_${_tmode}.idc"
    chmod 0644 "$WORK/vendor_root/usr/idc/Vendor_04f3_Product_323b_${_tmode}.idc"
    setfattr -n security.selinux -v "$IDC_CTX" "$WORK/vendor_root/usr/idc/Vendor_04f3_Product_323b_${_tmode}.idc"
  done
  rm -f "$WORK/vendor_root/usr/idc/Vendor_04f3_Product_323b.idc"
  ln -s /data/vendor/input/Vendor_04f3_Product_323b.idc "$WORK/vendor_root/usr/idc/Vendor_04f3_Product_323b.idc"
  setfattr -h -n security.selinux -v "$IDC_CTX" "$WORK/vendor_root/usr/idc/Vendor_04f3_Product_323b.idc"

  # Biased keyboard backlight curve (0,20,40,80,85,90,95,100%): default middle toggle lands in
  # the quiet >=80% PWM zone (no coil whine) while still allowing dimming down to 40%/20%/0%.
  KBD_IDC="$WORK/vendor_root/usr/idc/AT_Translated_Set_2_keyboard.idc"
  if [[ -f "$KBD_IDC" ]]; then
    grep -v "keyboard\.backlight\.brightnessLevels" "$KBD_IDC" > "$WORK/kbd_idc.tmp" || true
    printf "\nkeyboard.backlight.brightnessLevels = 0,51,102,204,217,230,243,255\n" >> "$WORK/kbd_idc.tmp"
    cat "$WORK/kbd_idc.tmp" > "$KBD_IDC"
    rm -f "$WORK/kbd_idc.tmp"
    chmod 0644 "$KBD_IDC"
    setfattr -n security.selinux -v "$IDC_CTX" "$KBD_IDC"
  fi

  # Restore CrOS EC charge-control HAL rc + VINTF (Churro security-software drops them for generic PCs,
  # but redrix has a real /dev/cros_ec for 80% battery charging optimization).
  cp "$ROOT_DIR/power/hal_desktop_charge_control_default.rc" "$WORK/vendor_root/etc/init/hal_desktop_charge_control_default.rc"
  chmod 0644 "$WORK/vendor_root/etc/init/hal_desktop_charge_control_default.rc"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/init/hal_desktop_charge_control_default.rc"

  cp "$ROOT_DIR/power/com.android.desktop.power.charge_control.xml" "$WORK/vendor_root/etc/vintf/manifest/com.android.desktop.power.charge_control.xml"
  chmod 0644 "$WORK/vendor_root/etc/vintf/manifest/com.android.desktop.power.charge_control.xml"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/vintf/manifest/com.android.desktop.power.charge_control.xml"

  # Install HP Elite Dragonfly (redrix) B&O 3-band DRC + 4 selectable 8-band EQ presets, volume curve, and pop-free mixer_paths
  for _adir in "$WORK/vendor_root/etc/audio/sofrt5682" "$WORK/vendor_root/etc/audio/sofrt5682_hdmi"; do
    if [[ -d "$_adir" ]]; then
      for _preset in balanced stock vocal cinema; do
        cp "$ROOT_DIR/audio/dsp_${_preset}.ini" "$_adir/dsp_${_preset}.ini"
        chmod 0644 "$_adir/dsp_${_preset}.ini"
        setfattr -n security.selinux -v "$RC_CTX" "$_adir/dsp_${_preset}.ini"
      done
      rm -f "$_adir/dsp.ini"
      ln -s /data/vendor/audio/dsp.ini "$_adir/dsp.ini"
      setfattr -h -n security.selinux -v "$RC_CTX" "$_adir/dsp.ini"
      cp "$ROOT_DIR/audio/volume_curves.xml" "$_adir/volume_curves.xml"
      chmod 0644 "$_adir/volume_curves.xml"
      setfattr -n security.selinux -v "$RC_CTX" "$_adir/volume_curves.xml"
      cp "$ROOT_DIR/audio/mixer_paths.xml" "$_adir/mixer_paths.xml"
      chmod 0644 "$_adir/mixer_paths.xml"
      setfattr -n security.selinux -v "$RC_CTX" "$_adir/mixer_paths.xml"
    fi
  done

  # Disable lapis CS35L56 sound_card_init (redrix uses 4x MAX98390 with kernel DSM firmware)
  cp "$ROOT_DIR/audio/redrix-audio-disable-sci.rc" "$WORK/vendor_root/etc/init/redrix-audio-disable-sci.rc"
  chmod 0644 "$WORK/vendor_root/etc/init/redrix-audio-disable-sci.rc"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/init/redrix-audio-disable-sci.rc"

  # Provide redrix x86_pkg_temp + Intel RAPL package-0 thermal telemetry config (fixes ThermalHAL empty-config errors)
  cp "$ROOT_DIR/power/thermal_info_config.json" "$WORK/vendor_root/etc/thermal_info_config.json"
  chmod 0644 "$WORK/vendor_root/etc/thermal_info_config.json"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/thermal_info_config.json"

  # Install redrix 12-thread Alder Lake (2P+8E) powerhint.json (uclamp.min=0, cpuset 0-11/4-11, EPP=balance_power)
  cp "$ROOT_DIR/power/powerhint.json" "$WORK/vendor_root/etc/powerhint.json"
  chmod 0644 "$WORK/vendor_root/etc/powerhint.json"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/powerhint.json"

  # Purge old vendor copy of redrix-kernel-tuning.rc and install vendor_init half (swappiness + nmi_watchdog)
  rm -f "$WORK/vendor_root/etc/init/redrix-kernel-tuning.rc"
  cp "$ROOT_DIR/power/redrix-vendor-tuning.rc" "$WORK/vendor_root/etc/init/redrix-vendor-tuning.rc"
  chmod 0644 "$WORK/vendor_root/etc/init/redrix-vendor-tuning.rc"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/init/redrix-vendor-tuning.rc"

  # Install calibrated 500-nit displayconfig for redrix BOE 2678 internal panel
  mkdir -p "$WORK/vendor_root/etc/displayconfig"
  cp "$ROOT_DIR/power/display_id_4614471226077136640.xml" "$WORK/vendor_root/etc/displayconfig/display_id_4614471226077136640.xml"
  chmod 0644 "$WORK/vendor_root/etc/displayconfig/display_id_4614471226077136640.xml"
  setfattr -n security.selinux -v "$RC_CTX" "$WORK/vendor_root/etc/displayconfig/display_id_4614471226077136640.xml"

  # Ensure reverted keyboard backlight daemon is purged if present in rolling baseline
  rm -f "$WORK/vendor_root/bin/redrix_kbd_backlightd" "$WORK/vendor_root/etc/init/redrix-kbd-backlight.rc"

  if ! grep -q "redrix_otad_exec" "$WORK/vendor_root/etc/selinux/vendor_file_contexts"; then
    printf "\n/vendor/bin/redrix_otad u:object_r:redrix_otad_exec:s0\n" >> "$WORK/vendor_root/etc/selinux/vendor_file_contexts"
    setfattr -n security.selinux -v "$FC_CTX" "$WORK/vendor_root/etc/selinux/vendor_file_contexts"
  fi
  if ! grep -q "redrix_audio_data_file" "$WORK/vendor_root/etc/selinux/vendor_file_contexts"; then
    printf "\n/data/vendor/audio(/.*)? u:object_r:redrix_audio_data_file:s0\n" >> "$WORK/vendor_root/etc/selinux/vendor_file_contexts"
    setfattr -n security.selinux -v "$FC_CTX" "$WORK/vendor_root/etc/selinux/vendor_file_contexts"
  fi
  if ! grep -q "redrix_input_data_file" "$WORK/vendor_root/etc/selinux/vendor_file_contexts"; then
    printf "\n/data/vendor/input(/.*)? u:object_r:redrix_input_data_file:s0\n" >> "$WORK/vendor_root/etc/selinux/vendor_file_contexts"
    setfattr -n security.selinux -v "$FC_CTX" "$WORK/vendor_root/etc/selinux/vendor_file_contexts"
  fi
  if ! grep -q "(type redrix_otad)" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"; then
    printf "\n" >> "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
    cat "$ROOT_DIR/ota/sepolicy_redrix_otad.cil" >> "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
    setfattr -n security.selinux -v "$CIL_CTX" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
  elif ! grep -q "redrix_otad sysfs_thermal_202604" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"; then
    printf "\n(allow redrix_otad sysfs_202604 (dir (search)))\n(allow redrix_otad sysfs_thermal_202604 (dir (search read open getattr)))\n(allow redrix_otad sysfs_thermal_202604 (lnk_file (read getattr)))\n(allow redrix_otad sysfs_thermal_202604 (file (read open getattr)))\n" >> "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
    setfattr -n security.selinux -v "$CIL_CTX" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
  fi
  if ! grep -q "(type redrix_audio_data_file)" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"; then
    printf "\n" >> "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
    cat "$ROOT_DIR/audio/sepolicy_redrix_audio.cil" >> "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
    setfattr -n security.selinux -v "$CIL_CTX" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
  fi
  if ! grep -q "(type redrix_input_data_file)" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"; then
    printf "\n" >> "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
    cat "$ROOT_DIR/touchpad/sepolicy_redrix_input.cil" >> "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
    setfattr -n security.selinux -v "$CIL_CTX" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
  elif ! grep -q "redrix_input_data_file (file (read getattr open map))" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"; then
    printf "\n(allow system_server_202604 redrix_input_data_file (file (map)))\n" >> "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
    setfattr -n security.selinux -v "$CIL_CTX" "$WORK/vendor_root/etc/selinux/vendor_sepolicy.cil"
  fi

  "$MKFS_EROFS" -zlz4hc,12 -C262144 -T0 "${MKFS_WORKERS[@]}" \
    -U c1dea119-887f-5382-87f8-0fc5aca56a5c \
    --mount-point=/vendor \
    "$WORK/vendor_out.img" "$WORK/vendor_root"
  "$FSCK_EROFS" "$WORK/vendor_out.img"
  gzip -c -6 "$WORK/vendor_out.img" > "$OUT_DIR/vendor_a.img.gz"
  PART_ARGS+=(--part "vendor_a=$OUT_DIR/vendor_a.img.gz")
  if ! cmp -s "$WORK/vendor_in.img" "$WORK/vendor_out.img"; then
    DELTA_ARGS+=(--delta-part "vendor_a=$WORK/vendor_in.img:$WORK/vendor_out.img")
  else
    echo "[SKIP] vendor_a unchanged from baseline; omitting from delta OTA"
  fi
fi

if [[ -n "$BASE_SYSEXT" && -f "$BASE_SYSEXT" ]]; then
  echo "[PATCH] Unpacking baseline system_ext_a: $BASE_SYSEXT"
  mkdir -p "$WORK/sysext_root"
  if [[ "$BASE_SYSEXT" == *.gz ]]; then
    gzip -dc "$BASE_SYSEXT" > "$WORK/sysext_in.img"
  else
    cp "$BASE_SYSEXT" "$WORK/sysext_in.img"
  fi
  "$FSCK_EROFS" --extract="$WORK/sysext_root" --xattrs --preserve "$WORK/sysext_in.img" >/dev/null

  cp "$OUT_DIR/RedrixConvertibleOverlay.apk" "$WORK/sysext_root/overlay/RedrixConvertibleOverlay.apk"
  chmod 0644 "$WORK/sysext_root/overlay/RedrixConvertibleOverlay.apk"
  setfattr -n security.selinux -v "u:object_r:vendor_overlay_file:s0" "$WORK/sysext_root/overlay/RedrixConvertibleOverlay.apk"
  touch "$WORK/sysext_root/overlay" "$WORK/sysext_root/overlay/RedrixConvertibleOverlay.apk"
  rm -f "$WORK/sysext_root/overlay/RedrixStatusBarOverlay.apk"

  cp "$ROOT_DIR/overlay/android.hardware.sensor.redrix.xml" "$WORK/sysext_root/etc/permissions/android.hardware.sensor.redrix.xml"
  chmod 0644 "$WORK/sysext_root/etc/permissions/android.hardware.sensor.redrix.xml"
  setfattr -n security.selinux -v "u:object_r:system_file:s0" "$WORK/sysext_root/etc/permissions/android.hardware.sensor.redrix.xml"

  # On-demand RedrixUpdater priv-app + init trigger + SELinux (0 idle background footprint)
  mkdir -p "$WORK/sysext_root/priv-app/RedrixUpdater"
  chmod 0755 "$WORK/sysext_root/priv-app/RedrixUpdater"
  setfattr -n security.selinux -v "u:object_r:system_file:s0" "$WORK/sysext_root/priv-app/RedrixUpdater"
  cp "$OUT_DIR/RedrixUpdater.apk" "$WORK/sysext_root/priv-app/RedrixUpdater/RedrixUpdater.apk"
  chmod 0644 "$WORK/sysext_root/priv-app/RedrixUpdater/RedrixUpdater.apk"
  setfattr -n security.selinux -v "u:object_r:system_file:s0" "$WORK/sysext_root/priv-app/RedrixUpdater/RedrixUpdater.apk"
  # Touch BOTH the directory and APK so Android PackageCacher invalidates stale cached manifest/icon
  touch "$WORK/sysext_root/priv-app/RedrixUpdater" "$WORK/sysext_root/priv-app/RedrixUpdater/RedrixUpdater.apk"

  cp "$ROOT_DIR/ota/redrix-ota-trigger.rc" "$WORK/sysext_root/etc/init/redrix-ota-trigger.rc"
  chmod 0644 "$WORK/sysext_root/etc/init/redrix-ota-trigger.rc"
  setfattr -n security.selinux -v "u:object_r:system_file:s0" "$WORK/sysext_root/etc/init/redrix-ota-trigger.rc"

  # Install redrix kernel power and 16GB RAM sysctl tuning under system_ext (runs as init, allowed to write proc_dirty)
  cp "$ROOT_DIR/power/redrix-kernel-tuning.rc" "$WORK/sysext_root/etc/init/redrix-kernel-tuning.rc"
  chmod 0644 "$WORK/sysext_root/etc/init/redrix-kernel-tuning.rc"
  setfattr -n security.selinux -v "u:object_r:system_file:s0" "$WORK/sysext_root/etc/init/redrix-kernel-tuning.rc"

  # Install oneshot BOE0A76 hardware CTM display color preset applier
  mkdir -p "$WORK/sysext_root/bin"
  cp "$ROOT_DIR/power/redrix_color_apply.sh" "$WORK/sysext_root/bin/redrix_color_apply.sh"
  chmod 0755 "$WORK/sysext_root/bin/redrix_color_apply.sh"
  setfattr -n security.selinux -v "u:object_r:redrix_color_apply_exec:s0" "$WORK/sysext_root/bin/redrix_color_apply.sh"

  # Extend AudioFlinger standby timeout from 3s to 10min (600000ms) to eliminate 3s/6s pop,
  # and enable Google's 16GB RAM ART compiler inlining tuning (redrix has 16GB RAM).
  SYSEXT_PROP="$WORK/sysext_root/etc/build.prop"
  if [[ -f "$SYSEXT_PROP" ]]; then
    BP_CTX="$(getfattr -n security.selinux --only-values "$SYSEXT_PROP" 2>/dev/null || echo "u:object_r:system_file:s0")"
    grep -vE "^(ro\.audio\.flinger_standbytime_ms|dalvik\.vm\.inline-max-total-instructions|dalvik\.vm\.inline-max-instructions-for-small-method)=" "$SYSEXT_PROP" > "$WORK/se_bp.tmp" || true
    printf "\nro.audio.flinger_standbytime_ms=600000\ndalvik.vm.inline-max-total-instructions=1280\ndalvik.vm.inline-max-instructions-for-small-method=5\n" >> "$WORK/se_bp.tmp"
    cat "$WORK/se_bp.tmp" > "$SYSEXT_PROP"
    rm -f "$WORK/se_bp.tmp"
    chmod 0600 "$SYSEXT_PROP"
    setfattr -n security.selinux -v "$BP_CTX" "$SYSEXT_PROP"
  fi

  if ! grep -q "persist.redrix.touchpad.force" "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"; then
    SPROP_CTX="$(getfattr -n security.selinux --only-values "$WORK/sysext_root/etc/selinux/system_ext_property_contexts")"
    if ! grep -q "redrix.ota.active" "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"; then
      printf "\n# Redrix on-demand OTA trigger\nredrix.ota.active u:object_r:redrix_ota_ctrl_prop:s0 exact string\n" \
        >> "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"
    fi
    if ! grep -q "persist.redrix.audio.preset" "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"; then
      printf "persist.redrix.audio.preset u:object_r:redrix_ota_ctrl_prop:s0 exact string\n" \
        >> "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"
    fi
    if ! grep -q "persist.redrix.power.mode" "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"; then
      printf "persist.redrix.power.mode u:object_r:redrix_ota_ctrl_prop:s0 exact string\n" \
        >> "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"
    fi
    printf "persist.redrix.touchpad.force u:object_r:redrix_ota_ctrl_prop:s0 exact string\n" \
      >> "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"
    setfattr -n security.selinux -v "$SPROP_CTX" "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"
  fi
  if ! grep -q "persist.redrix.display.color" "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"; then
    SPROP_CTX="$(getfattr -n security.selinux --only-values "$WORK/sysext_root/etc/selinux/system_ext_property_contexts")"
    printf "persist.redrix.display.color u:object_r:redrix_ota_ctrl_prop:s0 exact string\n" \
      >> "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"
    setfattr -n security.selinux -v "$SPROP_CTX" "$WORK/sysext_root/etc/selinux/system_ext_property_contexts"
  fi
  if ! grep -q "redrix_color_apply_exec" "$WORK/sysext_root/etc/selinux/system_ext_file_contexts"; then
    SFC_CTX="$(getfattr -n security.selinux --only-values "$WORK/sysext_root/etc/selinux/system_ext_file_contexts")"
    printf "\n/system_ext/bin/redrix_color_apply\\.sh u:object_r:redrix_color_apply_exec:s0\n" \
      >> "$WORK/sysext_root/etc/selinux/system_ext_file_contexts"
    setfattr -n security.selinux -v "$SFC_CTX" "$WORK/sysext_root/etc/selinux/system_ext_file_contexts"
  fi
  if ! grep -q "org.churro.redrix.updater" "$WORK/sysext_root/etc/selinux/system_ext_seapp_contexts"; then
    SAPP_CTX="$(getfattr -n security.selinux --only-values "$WORK/sysext_root/etc/selinux/system_ext_seapp_contexts")"
    printf "\nuser=_app isPrivApp=true domain=redrix_updater_app type=app_data_file name=org.churro.redrix.updater levelFrom=all\n" \
      >> "$WORK/sysext_root/etc/selinux/system_ext_seapp_contexts"
    setfattr -n security.selinux -v "$SAPP_CTX" "$WORK/sysext_root/etc/selinux/system_ext_seapp_contexts"
  fi
  if ! grep -q "(type redrix_updater_app)" "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"; then
    SCIL_CTX="$(getfattr -n security.selinux --only-values "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil")"
    printf "\n" >> "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"
    cat "$ROOT_DIR/ota/sepolicy_redrix_updater_app.cil" >> "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"
    setfattr -n security.selinux -v "$SCIL_CTX" "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"
  fi
  if ! grep -q "(type redrix_color_apply)" "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"; then
    SCIL_CTX="$(getfattr -n security.selinux --only-values "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil")"
    printf "\n" >> "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"
    cat "$ROOT_DIR/power/sepolicy_redrix_color.cil" >> "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"
    setfattr -n security.selinux -v "$SCIL_CTX" "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"
  elif ! grep -q "redrix_color_apply sysfs_devices_system_cpu" "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"; then
    SCIL_CTX="$(getfattr -n security.selinux --only-values "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil")"
    printf "\n(dontaudit init redrix_color_apply (process (noatsecure)))\n(allow init redrix_color_apply (process (siginh rlimitinh)))\n(allow redrix_color_apply sysfs_devices_system_cpu (file (read write open getattr)))\n" >> "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"
    setfattr -n security.selinux -v "$SCIL_CTX" "$WORK/sysext_root/etc/selinux/system_ext_sepolicy.cil"
  fi

  # Disable udsattestation binder wait loop when Ti50/GSC is absent
  if [[ -f "$WORK/sysext_root/etc/init/zz-churro-security.rc" ]] && ! grep -q "udsattestation" "$WORK/sysext_root/etc/init/zz-churro-security.rc"; then
    SSEC_CTX="$(getfattr -n security.selinux --only-values "$WORK/sysext_root/etc/init/zz-churro-security.rc")"
    cat >> "$WORK/sysext_root/etc/init/zz-churro-security.rc" <<'EORC'

service android.system.desktop.security.udsattestation /system/bin/udsattestation
    override
    class main
    oneshot
    user hsm
    group hsm inet
    disabled
EORC
    setfattr -n security.selinux -v "$SSEC_CTX" "$WORK/sysext_root/etc/init/zz-churro-security.rc"
  fi

  # Omit -T0 on system_ext_a so updated APKs (RedrixUpdater.apk) get a fresh mtime
  # and Android PackageManagerService re-scans AndroidManifest.xml + Adaptive Icon cache
  # (untouched files preserve their original 1970-01-01 mtime via fsck.erofs --preserve).
  "$MKFS_EROFS" -zlz4hc,12 -C262144 "${MKFS_WORKERS[@]}" \
    -U cc7b99ca-15c5-5cf1-86af-97bcfc7de0c1 \
    --mount-point=/system_ext \
    "$WORK/sysext_out.img" "$WORK/sysext_root"
  "$FSCK_EROFS" "$WORK/sysext_out.img"
  gzip -c -6 "$WORK/sysext_out.img" > "$OUT_DIR/system_ext_a.img.gz"
  PART_ARGS+=(--part "system_ext_a=$OUT_DIR/system_ext_a.img.gz")
  if ! cmp -s "$WORK/sysext_in.img" "$WORK/sysext_out.img"; then
    DELTA_ARGS+=(--delta-part "system_ext_a=$WORK/sysext_in.img:$WORK/sysext_out.img")
  else
    echo "[SKIP] system_ext_a unchanged from baseline; omitting from delta OTA"
  fi
fi

echo "=== [5/5] Packing .gota OTA package(s) & manifest.json ==="
GOTA_NAME="redrix-ota-${BUILD_ID}.gota"
if [[ "${#PART_ARGS[@]}" -gt 0 || "${#KPART_ARG[@]}" -gt 0 ]]; then
  python3 "$ROOT_DIR/scripts/redrix_ota_pack.py" \
    --build-id "$BUILD_ID" \
    --desc "$DESC" \
    "${PART_ARGS[@]}" \
    "${KPART_ARG[@]}" \
    --out "$OUT_DIR/$GOTA_NAME"
fi

if [[ "${#DELTA_ARGS[@]}" -gt 0 && ( -x "$ROOT_DIR/tools/bin/hdiffz" || -n "$(command -v hdiffz || true)" ) ]]; then
  DELTA_NAME="redrix-ota-${BUILD_ID}-delta.gota"
  echo "[PACK] Also generating tiny HDiffPatch delta OTA: $DELTA_NAME"
  python3 "$ROOT_DIR/scripts/redrix_ota_pack.py" \
    --build-id "${BUILD_ID}-delta" \
    --desc "${DESC} (HDiffPatch delta)" \
    "${DELTA_ARGS[@]}" \
    "${KPART_ARG[@]}" \
    --out "$OUT_DIR/$DELTA_NAME"
fi

# Generate manifest.json for automated clients
python3 - "$OUT_DIR" "$BUILD_ID" "$DESC" <<'PYEOF'
import hashlib, json, os, sys, time
out_dir, build_id, desc = sys.argv[1], sys.argv[2], sys.argv[3]
packages = []
for fn in sorted(os.listdir(out_dir)):
    if not fn.endswith(".gota"):
        continue
    p = os.path.join(out_dir, fn)
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    packages.append({"name": fn, "size": os.path.getsize(p), "sha256": h.hexdigest()})

manifest = {
    "device": "redrix",
    "build_id": build_id,
    "description": desc,
    "built_at_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    "packages": packages,
}
with open(os.path.join(out_dir, "manifest.json"), "w", encoding="utf-8") as f:
    json.dump(manifest, f, indent=2, ensure_ascii=False)
print("[OK] Wrote manifest.json:", json.dumps(manifest, ensure_ascii=False))
PYEOF
