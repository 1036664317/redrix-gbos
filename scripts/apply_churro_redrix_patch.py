#!/usr/bin/env python3
"""
Apply zero-loop (unprivileged LXC) + stock-depthcharge (REDRIX_KPART, no MrChromebox)
patches to a cloned upstream project-churro directory on the build server.

Usage:
  python3 scripts/apply_churro_redrix_patch.py /path/to/project-churro
"""

import os
import sys


def replace_once(path: str, old: str, new: str, label: str):
    text = open(path, "r", encoding="utf-8").read()
    if new in text:
        print(f"[SKIP] Already patched: {label}")
        return
    if old not in text:
        raise RuntimeError(f"Pattern not found in {path} for: {label}")
    text = text.replace(old, new, 1)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(f"[OK] Patched: {label}")


def main():
    if len(sys.argv) != 2:
        print("Usage: python3 scripts/apply_churro_redrix_patch.py /path/to/project-churro")
        sys.exit(1)

    base = os.path.abspath(sys.argv[1])
    if not os.path.isfile(os.path.join(base, "churro.sh")):
        raise RuntimeError(f"Not a project-churro directory: {base}")

    # 1. tools/prepare.sh: extract boot_a with dd instead of losetup
    replace_once(
        os.path.join(base, "tools", "prepare.sh"),
        '''stop_bg() { local p; for p in ${BG_PIDS:-}; do grep -qa prepare.sh "/proc/$p/cmdline" 2>/dev/null && kill "$p"; done; true; }
L=$(losetup -f --show -r -P "$IMG"); trap 'rc=$?; losetup -d "$L"; [ "$rc" = 0 ] || stop_bg' EXIT; sleep 1
n=$(sgdisk -p "$L" | awk '$NF == "boot_a" {print $1}')
W=$C/image; mkdir -p "$W"; bootimg_extract "${L}p$n" "$W"''',
        '''stop_bg() { local p; for p in ${BG_PIDS:-}; do grep -qa prepare.sh "/proc/$p/cmdline" 2>/dev/null && kill "$p"; done; true; }
trap 'rc=$?; [ "$rc" = 0 ] || stop_bg' EXIT
n=$(sgdisk -p "$IMG" | awk '$NF == "boot_a" {print $1}')
read -r _bs _be < <(sgdisk -i "$n" "$IMG" | awk -F': ' '/First sector/ {split($2,a," "); f=a[1]} /Last sector/ {split($2,a," "); l=a[1]} END {print f, l}')
W=$C/image; mkdir -p "$W"
dd if="$IMG" of="$W/boot_a.img" bs=512 skip="$_bs" count=$((_be - _bs + 1)) status=none
bootimg_extract "$W/boot_a.img" "$W"''',
        "tools/prepare.sh (userspace boot_a extract)",
    )

    # 2. lib/emu-image.sh: slice vendor.img / system.img with dd instead of losetup
    replace_once(
        os.path.join(base, "lib", "emu-image.sh"),
        """  if [ "$p" = vendor ]; then   # vendor.img: GPT, ext4 in p1
    unzip -q -o "$Z" '*/vendor.img' -d "$T"
    L=$(losetup -f --show -r -P "$(find "$T" -name vendor.img)"); sleep 1
    debugfs -R "rdump / $D" "${L}p1" >/dev/null 2>&1; losetup -d "$L"
  else                         # system.img: GPT, p2 = super with ext4 logical partitions
    unzip -q -o "$Z" '*/system.img' -d "$T"
    L=$(losetup -f --show -r -P "$(find "$T" -name system.img)"); sleep 1
    read -r off size < <(python3 "${CHURRO_HERE:?}/lib/lpinfo.py" "${L}p2" "$p")
    local P; P=$(losetup -f --show -r -o "$off" --sizelimit "$size" "${L}p2")
    debugfs -R "rdump / $D" "$P" >/dev/null 2>&1; losetup -d "$P"; losetup -d "$L"
  fi""",
        """  if [ "$p" = vendor ]; then   # vendor.img: GPT, ext4 in p1 (userspace, no loop)
    unzip -q -o "$Z" '*/vendor.img' -d "$T"
    local vimg; vimg=$(find "$T" -name vendor.img | head -1)
    read -r _s _e < <(sgdisk -i 1 "$vimg" | awk -F': ' '/First sector/ {split($2,a," "); f=a[1]} /Last sector/ {split($2,a," "); l=a[1]} END {print f, l}')
    dd if="$vimg" of="$T/v1.ext4" bs=512 skip="$_s" count=$((_e - _s + 1)) status=none
    debugfs -R "rdump / $D" "$T/v1.ext4" >/dev/null 2>&1
  else                         # system.img: GPT, p2 = super with ext4 logical partitions (userspace, no loop)
    unzip -q -o "$Z" '*/system.img' -d "$T"
    local simg; simg=$(find "$T" -name system.img | head -1)
    read -r _s _e < <(sgdisk -i 2 "$simg" | awk -F': ' '/First sector/ {split($2,a," "); f=a[1]} /Last sector/ {split($2,a," "); l=a[1]} END {print f, l}')
    dd if="$simg" of="$T/s2.super" bs=512 skip="$_s" count=$((_e - _s + 1)) status=none
    read -r off size < <(python3 "${CHURRO_HERE:?}/lib/lpinfo.py" "$T/s2.super" "$p")
    dd if="$T/s2.super" of="$T/sp.ext4" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$size" status=none
    debugfs -R "rdump / $D" "$T/sp.ext4" >/dev/null 2>&1
  fi""",
        "lib/emu-image.sh (userspace debugfs extract)",
    )

    # 3. lib/repack.sh: slice EROFS partition with dd instead of losetup
    replace_once(
        os.path.join(base, "lib", "repack.sh"),
        '''  T=$(mktemp -d /tmp/churro-repack.XXXX); TMPDIRS="${TMPDIRS:-} $T"   # churro.sh's exit cleanup
  src=$(losetup -f --show -r -o "$off" --sizelimit "$size" "$super")
  "$EROFS_BIN/fsck.erofs" --extract="$T/root" --xattrs --preserve "$src" >/dev/null
  local uuid; uuid=$("$EROFS_BIN/dump.erofs" "$src" | awk '/UUID/ {print $NF}')
  losetup -d "$src"''',
        '''  T=$(mktemp -d /tmp/churro-repack.XXXX); TMPDIRS="${TMPDIRS:-} $T"   # churro.sh's exit cleanup
  dd if="$super" of="$T/src.erofs" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$size" status=none
  "$EROFS_BIN/fsck.erofs" --extract="$T/root" --xattrs --preserve "$T/src.erofs" >/dev/null
  local uuid; uuid=$("$EROFS_BIN/dump.erofs" "$T/src.erofs" | awk '/UUID/ {print $NF}')
  rm -f "$T/src.erofs"''',
        "lib/repack.sh (userspace EROFS extract)",
    )

    # 4. tools/check-sepolicy.sh: slice EROFS partition with dd instead of losetup
    replace_once(
        os.path.join(base, "tools", "check-sepolicy.sh"),
        """get() {  # get <partition> <path>: file from the patched partition, or nothing
  local off size L
  read -r off size < <(python3 "$HERE/../lib/lpinfo.py" "$SUPER" "${1}_a" 2>/dev/null) || return 0
  L=$(losetup -f --show -r -o "$off" --sizelimit "$size" "$SUPER")
  "${EROFS_BIN:-$B}/dump.erofs" --cat --path="$2" "$L" > "$X/f" 2>/dev/null && [ -s "$X/f" ] && mv "$X/f" "$X/$1.$(basename "$2")" || true
  losetup -d "$L"; [ -f "$X/$1.$(basename "$2")" ] && echo "$X/$1.$(basename "$2")" || true
}""",
        """get() {  # get <partition> <path>: file from the patched partition, or nothing (userspace)
  local off size
  read -r off size < <(python3 "$HERE/../lib/lpinfo.py" "$SUPER" "${1}_a" 2>/dev/null) || return 0
  dd if="$SUPER" of="$X/part.erofs" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$size" status=none
  "${EROFS_BIN:-$B}/dump.erofs" --cat --path="$2" "$X/part.erofs" > "$X/f" 2>/dev/null && [ -s "$X/f" ] && mv "$X/f" "$X/$1.$(basename "$2")" || true
  rm -f "$X/part.erofs"; [ -f "$X/$1.$(basename "$2")" ] && echo "$X/$1.$(basename "$2")" || true
}""",
        "tools/check-sepolicy.sh (userspace sepolicy check)",
    )

    # 5. churro.sh: add REDRIX_KPART userspace + stock-depthcharge output mode
    churro = os.path.join(base, "churro.sh")
    replace_once(
        churro,
        """part() { local n; n=$(sgdisk -p "$LOOP" | awk -v l="$1" '$NF == l {print $1; exit}'); [ -n "$n" ] || die "no partition $1"; echo "${LOOP}p$n"; }""",
        """part_num() { local n; n=$(sgdisk -p "$1" | awk -v l="$2" '$NF == l {print $1; exit}'); [ -n "$n" ] || die "no partition $2"; echo "$n"; }
part() {
  if [ -n "${REDRIX_PARTS_DIR:-}" ]; then
    echo "$REDRIX_PARTS_DIR/$1.img"
  else
    local n; n=$(part_num "$LOOP" "$1"); echo "${LOOP}p$n"
  fi
}
part_extract_file() {
  local img=$1 name=$2 dst=$3 n s e
  n=$(part_num "$img" "$name"); read -r s e _ < <(pinfo "$img" "$n")
  dd if="$img" of="$dst" bs=512 skip="$s" count=$((e - s + 1)) status=none
}
part_write_file() {
  local img=$1 name=$2 src=$3 n s e
  n=$(part_num "$img" "$name"); read -r s e _ < <(pinfo "$img" "$n")
  dd if="$src" of="$img" bs=512 seek="$s" conv=notrunc status=none
}""",
        "churro.sh (userspace part helpers)",
    )

    replace_once(
        churro,
        """  need losetup sgdisk mkfs.vfat grub-mkstandalone cpio lz4 od blkid""",
        """  if [ -n "${REDRIX_KPART:-}" ]; then
    need sgdisk cgpt mkfs.vfat mcopy cpio lz4 od
    [ -f "$REDRIX_KPART" ] || die "REDRIX_KPART not found: $REDRIX_KPART"
  else
    need losetup sgdisk mkfs.vfat grub-mkstandalone cpio lz4 od blkid
  fi""",
        "churro.sh (REDRIX_KPART tool check)",
    )

    replace_once(
        churro,
        """  LOOP=$(losetup -f --show -P "$out"); udevadm settle 2>/dev/null || sleep 1
  local W; W=$(mktemp -d /tmp/churro.XXXX); TMPDIRS="$TMPDIRS $W"
  export CHURRO_NOTES=$W/notes; : > "$CHURRO_NOTES"   # lib/note.sh: listed at the end""",
        """  local W; W=$(mktemp -d /tmp/churro.XXXX); TMPDIRS="$TMPDIRS $W"
  export CHURRO_NOTES=$W/notes; : > "$CHURRO_NOTES"   # lib/note.sh: listed at the end
  if [ -n "${REDRIX_KPART:-}" ]; then
    REDRIX_PARTS_DIR="$W/parts"; mkdir -p "$REDRIX_PARTS_DIR"
    log "userspace LXC mode (REDRIX_KPART): extracting boot/vbmeta/super without losetup"
    for _pn in boot_a init_boot_a vendor_boot_a vbmeta_a super; do
      part_extract_file "$out" "$_pn" "$REDRIX_PARTS_DIR/$_pn.img"
    done
  else
    LOOP=$(losetup -f --show -P "$out"); udevadm settle 2>/dev/null || sleep 1
  fi""",
        "churro.sh (userspace partition extract)",
    )

    replace_once(
        churro,
        """    bash "$HERE/tools/check-sepolicy.sh" "$(part super)"
  fi""",
        """    bash "$HERE/tools/check-sepolicy.sh" "$(part super)"
    if [ -n "${REDRIX_KPART:-}" ]; then
      log "writing patched vbmeta_a and super back into $out"
      part_write_file "$out" vbmeta_a "$REDRIX_PARTS_DIR/vbmeta_a.img"
      part_write_file "$out" super    "$REDRIX_PARTS_DIR/super.img"
    fi
  fi""",
        "churro.sh (write back vbmeta_a and super)",
    )

    replace_once(
        churro,
        """  local va vb b; va=$(part vbmeta_a); va=${va##*p}; vb=$(part vbmeta_b); vb=${vb##*p}
  for b in 48 49 50 51 52 53 54 55 56; do sgdisk -A "$vb:clear:$b" "$LOOP" >/dev/null; done
  for b in 48 49 50 51 56; do sgdisk -A "$va:set:$b" "$LOOP" >/dev/null; done

  # Log partition: the image's KERN-A (512 MiB, unused legacy ChromeOS kernel slot, all zeros)
  # becomes a FAT32 "basic data" partition, so Windows shows it as a drive (the ESP is hidden).
  local ln; ln=$(sgdisk -p "$LOOP" | awk '$NF == "KERN-A" || $NF == "CHURRO-LOG" {print $1; exit}')
  if [ -n "$ln" ]; then
    log "log partition: p$ln -> CHURRO-LOG (FAT32)"
    sgdisk -t "$ln:0700" -c "$ln:CHURRO-LOG" "$LOOP" >/dev/null
    mkfs.vfat -F 32 -n CHURRO-LOG "${LOOP}p$ln" >/dev/null
    # Fixed-size log files, pre-filled with blank lines: the boot logger only overwrites them in
    # place, so the FAT/directory never change at boot and a power cut can't corrupt them.
    local lm; lm=$(mktemp -d); mount "${LOOP}p$ln" "$lm"
    head -c $((64 << 20)) /dev/zero | tr '\\0' '\\n' > "$lm/boot.log"
    for f in boot.prev.log logcat.log logcat.prev.log audio.log audio.prev.log; do cp "$lm/boot.log" "$lm/$f"; done
    umount "$lm"; rmdir "$lm"
  fi""",
        """  local va vb b; va=$(part_num "$out" vbmeta_a); vb=$(part_num "$out" vbmeta_b)
  local _tgt="${LOOP:-$out}"
  for b in 48 49 50 51 52 53 54 55 56; do sgdisk -A "$vb:clear:$b" "$_tgt" >/dev/null; done
  for b in 48 49 50 51 56; do sgdisk -A "$va:set:$b" "$_tgt" >/dev/null; done

  local ln=""
  if [ -z "${REDRIX_KPART:-}" ]; then
    ln=$(sgdisk -p "$LOOP" | awk '$NF == "KERN-A" || $NF == "CHURRO-LOG" {print $1; exit}')
    if [ -n "$ln" ]; then
      log "log partition: p$ln -> CHURRO-LOG (FAT32)"
      sgdisk -t "$ln:0700" -c "$ln:CHURRO-LOG" "$LOOP" >/dev/null
      mkfs.vfat -F 32 -n CHURRO-LOG "${LOOP}p$ln" >/dev/null
      local lm; lm=$(mktemp -d); mount "${LOOP}p$ln" "$lm"
      head -c $((64 << 20)) /dev/zero | tr '\\0' '\\n' > "$lm/boot.log"
      for f in boot.prev.log logcat.log logcat.prev.log audio.log audio.prev.log; do cp "$lm/boot.log" "$lm/$f"; done
      umount "$lm"; rmdir "$lm"
    fi
  fi""",
        "churro.sh (vbmeta slots + preserve KERN-A)",
    )

    replace_once(
        churro,
        '''  sgdisk -G "$LOOP" >/dev/null; blockdev --rereadpt "$LOOP" 2>/dev/null || true; udevadm settle 2>/dev/null || sleep 1
  log "populating EFI-SYSTEM"
  # churro/build.txt: Google's build + when Churro built this (disk-install: update old -> new)
  { echo "$binfo"; echo "CHURRO_BUILT=$(date -u +%Y-%m-%dT%H:%MZ)"; } > "$W/build.txt"
  case ",$feats," in *,disk-install,*) export CHURRO_INSTALLER=1 ;; esac
  case ",$feats," in *,boot-splash,*) export CHURRO_SPLASH="$HERE/features/boot-splash" ;; esac
  esp_build "$(part EFI-SYSTEM)" "$W" "$vcmd" "$bsrc" "${ln:+${LOOP}p$ln}"''',
        '''  if [ -n "${REDRIX_KPART:-}" ]; then
    sgdisk -G "$out" >/dev/null
    local espn esp_uuid kn rn rs re
    espn=$(part_num "$out" EFI-SYSTEM)
    read -r _ _ _ esp_uuid _ _ < <(pinfo "$out" "$espn")
    esp_uuid=$(echo "$esp_uuid" | tr '[:upper:]' '[:lower:]')
    kn=$(part_num "$out" KERN-A)
    rn=$(part_num "$out" ROOT-B)
    read -r rs re _ < <(pinfo "$out" "$rn")

    log "REDRIX stock-depthcharge mode: writing trampoline.kpart -> KERN-A (p$kn) and Churro kernel/initrd -> GBOS_BOOT (p$rn)"
    part_write_file "$out" KERN-A "$REDRIX_KPART"
    cgpt boot -p "$out"
    cgpt add -i "$kn" -P 15 -T 5 -S 1 "$out"
    local kb; kb=$(sgdisk -p "$out" | awk '$NF == "KERN-B" {print $1; exit}')
    [ -n "$kb" ] && cgpt add -i "$kb" -P 0 -T 0 -S 0 "$out"

    sgdisk -t "$rn:0700" -c "$rn:GBOS_BOOT" "$out" >/dev/null
    local rimg="$W/gbos_boot.fat"
    truncate -s $(((re - rs + 1) * 512)) "$rimg"
    mkfs.vfat -F 32 -n "GBOS_BOOT" "$rimg" >/dev/null

    vcmd=$(printf '%s' "$vcmd" | sed -E 's/ ?(intel_iommu|iommu\\.passthrough)=[^ ]*//g')
    local rcmd="$vcmd intel_iommu=on androidboot.boot_part_uuid=$esp_uuid androidboot.boot_source=$bsrc i915.force_probe=46a8 i915.enable_guc=3 i915.enable_psr=0 ${CHURRO_EXTRA_ARGS:-} androidboot.churro.gfx=mesa androidboot.churro.vulkan=intel"
    printf '%s\\n' "$rcmd" > "$W/gbos_cmdline.txt"
    cp "$W/kernel" "$W/gbos_kernel"
    cp "$W/initrd.img" "$W/gbos_initrd.img"
    mcopy -i "$rimg" "$W/gbos_kernel" "$W/gbos_initrd.img" "$W/gbos_cmdline.txt" ::/
    dd if="$rimg" of="$out" bs=512 seek="$rs" conv=notrunc status=none
    log "GBOS_BOOT populated (ESP PARTUUID=$esp_uuid)"
  else
    sgdisk -G "$LOOP" >/dev/null; blockdev --rereadpt "$LOOP" 2>/dev/null || true; udevadm settle 2>/dev/null || sleep 1
    log "populating EFI-SYSTEM"
    { echo "$binfo"; echo "CHURRO_BUILT=$(date -u +%Y-%m-%dT%H:%MZ)"; } > "$W/build.txt"
    case ",$feats," in *,disk-install,*) export CHURRO_INSTALLER=1 ;; esac
    case ",$feats," in *,boot-splash,*) export CHURRO_SPLASH="$HERE/features/boot-splash" ;; esac
    esp_build "$(part EFI-SYSTEM)" "$W" "$vcmd" "$bsrc" "${ln:+${LOOP}p$ln}"
  fi''',
        "churro.sh (REDRIX_KPART KERN-A + GBOS_BOOT output)",
    )

    # 6. gfx/build-mesa.sh: move -static-libstdc++ to [built-in options] cpp_link_args (Meson 1.13+ fix)
    replace_once(
        os.path.join(base, "gfx", "build-mesa.sh"),
        """cpp = ['$TC/x86_64-linux-android$API-clang++', '-fno-exceptions', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-static-libstdc++']""",
        """cpp = ['$TC/x86_64-linux-android$API-clang++', '-fno-exceptions', '-fno-unwind-tables', '-fno-asynchronous-unwind-tables']""",
        "gfx/build-mesa.sh (remove -static-libstdc++ from cpp)",
    )
    replace_once(
        os.path.join(base, "gfx", "build-mesa.sh"),
        """endian = 'little'
EOF""",
        """endian = 'little'
[built-in options]
cpp_link_args = ['-static-libstdc++']
EOF""",
        "gfx/build-mesa.sh (add cpp_link_args for -static-libstdc++)",
    )

    # 7. features/drivers-extra, firmware-extra, display-density: slice $CHURRO_SUPER without losetup
    replace_once(
        os.path.join(base, "features", "drivers-extra", "patch-vendor_dlkm.sh"),
        '''L=$(losetup -f --show -r -o "$off" --sizelimit "$size" "$CHURRO_SUPER")
"$EROFS_BIN/fsck.erofs" --extract="$W/sys" "$L" >/dev/null || true; losetup -d "$L"''',
        '''dd if="$CHURRO_SUPER" of="$W/sys.erofs" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$size" status=none
"$EROFS_BIN/fsck.erofs" --extract="$W/sys" "$W/sys.erofs" >/dev/null || true; rm -f "$W/sys.erofs"''',
        "features/drivers-extra/patch-vendor_dlkm.sh (no losetup)",
    )
    replace_once(
        os.path.join(base, "features", "firmware-extra", "patch-vendor.sh"),
        '''  L=$(losetup -f --show -r -o "$off" --sizelimit "$size" "$CHURRO_SUPER")
  "$EROFS_BIN/fsck.erofs" --extract="$M/$p" "$L" >/dev/null || true
  losetup -d "$L"''',
        '''  dd if="$CHURRO_SUPER" of="$M/$p.erofs" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$size" status=none
  "$EROFS_BIN/fsck.erofs" --extract="$M/$p" "$M/$p.erofs" >/dev/null || true
  rm -f "$M/$p.erofs"''',
        "features/firmware-extra/patch-vendor.sh (no losetup)",
    )
    replace_once(
        os.path.join(base, "features", "display-density", "patch-vendor.sh"),
        '''  L=$(losetup -f --show -r -o "$off" --sizelimit "$size" "$CHURRO_SUPER")
  for f in /build.prop /system/build.prop /etc/build.prop /prop.default /system/etc/prop.default; do
    v=$("$EROFS_BIN/dump.erofs" --cat --path=$f "$L" 2>/dev/null | sed -n 's/^ro\\.sf\\.lcd_density=//p' | tail -1) || true
    [ -z "$v" ] || note "display-density: ro.sf.lcd_density=$v in ${p%_a}$f wins: density stays $v (remove it there)"
  done
  losetup -d "$L"''',
        '''  _pe=$(mktemp /var/tmp/churro-dd.XXXX.erofs)
  dd if="$CHURRO_SUPER" of="$_pe" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$size" status=none
  for f in /build.prop /system/build.prop /etc/build.prop /prop.default /system/etc/prop.default; do
    v=$("$EROFS_BIN/dump.erofs" --cat --path=$f "$_pe" 2>/dev/null | sed -n 's/^ro\\.sf\\.lcd_density=//p' | tail -1) || true
    [ -z "$v" ] || note "display-density: ro.sf.lcd_density=$v in ${p%_a}$f wins: density stays $v (remove it there)"
  done
  rm -f "$_pe"''',
        "features/display-density/patch-vendor.sh (no losetup)",
    )

    # 8. Keep redrix Alder Lake GPU (46A8) in i915 modules.alias and blacklist xe (coreboot GuC sig fails on xe)
    replace_once(
        os.path.join(base, "features", "drivers-extra", "patch-vendor_dlkm.sh"),
        """if [ "$m" = i915 ]; then grep -viF -f <(sed 's/^/pci:v00008086d0000/' "$W/xeids") || true; else cat; fi""",
        """if [ "$m" = i915 ]; then grep -viF -f <(grep -vi '^46A8$' "$W/xeids" | sed 's/^/pci:v00008086d0000/') || true; else cat; fi""",
        "features/drivers-extra/patch-vendor_dlkm.sh (keep 46A8 for i915)",
    )
    # 8b. Strip any .ko from vendor_dlkm that is already built into Churro vmlinux (e.g. kfifo_buf, industrialio-triggered-buffer)
    replace_once(
        os.path.join(base, "features", "drivers-extra", "patch-vendor_dlkm.sh"),
        '''cat "$W/dep" "$W/dep.new" > "$D/modules.dep"''',
        '''cat "$W/dep" "$W/dep.new" > "$D/modules.dep"
if [ -f "$MD/modules.builtin" ]; then
  while read -r _bi; do
    _bko=$(basename "$_bi")
    [ -e "$D/$_bko" ] || continue
    echo "   vendor_dlkm: removing built-in duplicate $_bko"
    rm -f "$D/$_bko"
    sed -E "/^[^ ]*${_bko//./\\.}:/d; s| [^ ]*${_bko//./\\.}||g" "$D/modules.dep" > "$W/dep_bi"
    cat "$W/dep_bi" > "$D/modules.dep"
    if [ -f "$D/modules.load" ]; then
      grep -vF "$_bko" "$D/modules.load" > "$W/load_bi" || true
      cat "$W/load_bi" > "$D/modules.load"
    fi
  done < "$MD/modules.builtin"
fi''',
        "features/drivers-extra/patch-vendor_dlkm.sh (remove all vmlinux built-in duplicates for cros-ec-sensors)",
    )
    replace_once(
        churro,
        """local vcmd blk=spi_intel,spi_intel_pci,tpm,tpm_tis,tpm_tis_core,tpm_crb,tpm_tis_spi,tpm_tis_i2c_cr50""",
        """local vcmd blk=spi_intel,spi_intel_pci,tpm,tpm_tis,tpm_tis_core,tpm_crb,tpm_tis_spi,tpm_tis_i2c_cr50,xe""",
        "churro.sh (blacklist xe so i915 drives redrix 46A8)",
    )

    # 9. features/audio-generic/patch-vendor.sh: add HP Elite Dragonfly (redrix) sofrt5682 quad-amp + RT5682S + DMIC audio profile
    replace_once(
        os.path.join(base, "features", "audio-generic", "patch-vendor.sh"),
        """R=$T/etc/init/churro-audio.rc""",
        r"""# HP Elite Dragonfly Chromebook (redrix): sof-rt5682 (4x MAX98390 speakers + RT5682S headset + DMIC + HDMI 2..5)
for _suf in "" "_hdmi"; do
  d=$A/sofrt5682$_suf; mkdir -p "$d"; ids+=("sofrt5682$_suf")
  { cat <<EOF
<?xml version="1.0" encoding="utf-8"?>
<!-- Project Churro audio-generic: redrix sofrt5682, renamed $W at boot -->
<audio_config>
	<SoundCardName>hw:$W</SoundCardName>
	<HiFi>
		<Speaker>
			<PlaybackPCM>hw:$W,0</PlaybackPCM>
			<DSPLatency>0</DSPLatency>
		</Speaker>
		<Headphone>
			<PlaybackPCM>hw:$W,1</PlaybackPCM>
			<JackDev>sof-rt5682 Headset Jack</JackDev>
			<JackSwitch>2</JackSwitch>
			<DSPLatency>0</DSPLatency>
		</Headphone>
		<InternalMic>
			<CapturePCM>hw:$W,99</CapturePCM>
			<CaptureChannelMap>
				<FL>0</FL>
				<FR>1</FR>
			</CaptureChannelMap>
			<IntrinsicSensitivity>-2600</IntrinsicSensitivity>
			<DSPLatency>0</DSPLatency>
		</InternalMic>
		<Mic>
			<CapturePCM>hw:$W,1</CapturePCM>
			<JackDev>sof-rt5682 Headset Jack</JackDev>
			<DSPLatency>0</DSPLatency>
		</Mic>
EOF
    if [ "$_suf" = "_hdmi" ]; then
      for _h in 1 2 3 4; do
        _p=$((_h + 1))
        printf '\t\t<HDMI%d>\n\t\t\t<PlaybackPCM>hw:%s,%d</PlaybackPCM>\n\t\t\t<JackDev>sof-rt5682 HDMI/DP,pcm=%d</JackDev>\n\t\t\t<PlaybackChannels>2</PlaybackChannels>\n\t\t</HDMI%d>\n' $_h "$W" $_p $_p $_h
      done
    fi
    printf '\t</HiFi>\n</audio_config>\n'
  } > "$d/audio_config.xml"

  cat > "$d/mixer_paths.xml" <<'EOF'
<?xml version="1.0" encoding="utf-8"?>
<mixer enum_mixer_numeric_fallback="true">
	<ctl name="Stereo1 DAC MIXL DAC L1 Switch" value="0" />
	<ctl name="Stereo1 DAC MIXR DAC R1 Switch" value="0" />
	<ctl name="RECMIX1L CBJ Switch" value="1" />
	<ctl name="IF1 01 ADC Swap Mux" value="L/L" />
	<ctl name="CBJ Boost Volume" value="28" />
	<ctl name="Stereo1 ADC L Mux" value="ADC1 L" />
	<ctl name="Stereo1 ADC L1 Mux" value="ADC" />
	<ctl name="Stereo1 ADC MIXL ADC2 Switch" value="0" />
	<ctl name="Stereo1 ADC MIXL ADC1 Switch" value="1" />
	<ctl name="Left DAI Sel Mux" value="Left" />
	<ctl name="Tweeter Left DAI Sel Mux" value="Left" />
	<ctl name="Right DAI Sel Mux" value="Right" />
	<ctl name="Tweeter Right DAI Sel Mux" value="Right" />
	<ctl name="Left Digital Volume" value="153" />
	<ctl name="Tweeter Left Digital Volume" value="155" />
	<ctl name="Right Digital Volume" value="153" />
	<ctl name="Tweeter Right Digital Volume" value="155" />
	<ctl name="Left Current Limit" value="2.20A" />
	<ctl name="Tweeter Left Current Limit" value="2.20A" />
	<ctl name="Right Current Limit" value="2.20A" />
	<ctl name="Tweeter Right Current Limit" value="2.20A" />
	<ctl name="Left Boost Clock Phase" value="0" />
	<ctl name="Tweeter Left Boost Clock Phase" value="1" />
	<ctl name="Right Boost Clock Phase" value="2" />
	<ctl name="Tweeter Right Boost Clock Phase" value="3" />
	<path name="Speaker">
		<ctl name="Left Spk Switch" value="1" />
		<ctl name="Right Spk Switch" value="1" />
		<ctl name="TL Spk Switch" value="1" />
		<ctl name="TR Spk Switch" value="1" />
	</path>
	<path name="Headphone">
		<ctl name="Headphone Jack Switch" value="1" />
		<ctl name="Stereo1 DAC MIXL DAC L1 Switch" value="1" />
		<ctl name="Stereo1 DAC MIXR DAC R1 Switch" value="1" />
	</path>
	<path name="InternalMic" />
	<path name="Mic">
		<ctl name="Headset Mic Switch" value="1" />
	</path>
	<path name="HDMI1" />
	<path name="HDMI2" />
	<path name="HDMI3" />
	<path name="HDMI4" />
</mixer>
EOF
  cp "$A/${boards[0]}/volume_curves.xml" "$d/"
  [ -f "$A/${boards[0]}/dsp.ini" ] && cp "$A/${boards[0]}/dsp.ini" "$d/"
  _redrix_audio_dir="${REDRIX_AUDIO_DIR:-/root/gbos/chromebook/audio}"
  [ -f "$_redrix_audio_dir/dsp.ini" ] && cp "$_redrix_audio_dir/dsp.ini" "$d/dsp.ini"
  [ -f "$_redrix_audio_dir/volume_curves.xml" ] && cp "$_redrix_audio_dir/volume_curves.xml" "$d/volume_curves.xml"
  [ -f "$_redrix_audio_dir/mixer_paths.xml" ] && cp "$_redrix_audio_dir/mixer_paths.xml" "$d/mixer_paths.xml"
  find "$d" -exec chown -h root:root {} + -exec setfattr -h -n security.selinux -v "$CFG" {} \;
done
if [ -f "${REDRIX_AUDIO_DIR:-/root/gbos/chromebook/audio}/redrix-audio-disable-sci.rc" ]; then
  install -m 0644 -o root -g root "${REDRIX_AUDIO_DIR:-/root/gbos/chromebook/audio}/redrix-audio-disable-sci.rc" "$T/etc/init/redrix-audio-disable-sci.rc"
  setfattr -n security.selinux -v "$CFG" "$T/etc/init/redrix-audio-disable-sci.rc"
fi
if [ -f "${REDRIX_POWER_DIR:-/root/gbos/chromebook/power}/thermal_info_config.json" ]; then
  install -m 0644 -o root -g root "${REDRIX_POWER_DIR:-/root/gbos/chromebook/power}/thermal_info_config.json" "$T/etc/thermal_info_config.json"
  setfattr -n security.selinux -v "$CFG" "$T/etc/thermal_info_config.json"
fi
if [ -f "${REDRIX_POWER_DIR:-/root/gbos/chromebook/power}/powerhint.json" ]; then
  install -m 0644 -o root -g root "${REDRIX_POWER_DIR:-/root/gbos/chromebook/power}/powerhint.json" "$T/etc/powerhint.json"
  setfattr -n security.selinux -v "$CFG" "$T/etc/powerhint.json"
fi
if [ -f "${REDRIX_POWER_DIR:-/root/gbos/chromebook/power}/display_id_4614471226077136640.xml" ]; then
  mkdir -p "$T/etc/displayconfig"
  install -m 0644 -o root -g root "${REDRIX_POWER_DIR:-/root/gbos/chromebook/power}/display_id_4614471226077136640.xml" "$T/etc/displayconfig/display_id_4614471226077136640.xml"
  setfattr -n security.selinux -v "$CFG" "$T/etc/displayconfig/display_id_4614471226077136640.xml"
fi

# Copy redrix MAX98390 DSM calibration binaries into /vendor/firmware if dump tarball is available
_dump_tar="${REDRIX_DUMP_TAR:-$(ls /root/gbos/chromebook/scripts/redrix-hw-dump-*.tar.gz 2>/dev/null | head -1 || true)}"
if [ -n "$_dump_tar" ] && [ -f "$_dump_tar" ]; then
  _dt=$(mktemp -d /var/tmp/redrix-dsm.XXXX)
  tar -xzf "$_dump_tar" -C "$_dt" --wildcards '*dsm_param_*Google_Redrix.bin' 2>/dev/null || true
  _fwlbl=$(getfattr --only-values -n security.selinux "$T/firmware" 2>/dev/null | tr -d '\0' || echo "u:object_r:vendor_firmware_file:s0")
  find "$_dt" -name 'dsm_param_*Google_Redrix.bin' -type f | while read -r _f; do
    install -m 0644 -o root -g root "$_f" "$T/firmware/$(basename "$_f")"
    setfattr -n security.selinux -v "$_fwlbl" "$T/firmware/$(basename "$_f")"
  done
  rm -rf "$_dt"
  echo "   vendor: audio-generic: installed redrix MAX98390 DSM calibration firmware"
fi

R=$T/etc/init/churro-audio.rc""",
        "features/audio-generic/patch-vendor.sh (add redrix sofrt5682 quad-amp + RT5682S + DMIC)",
    )

    # 13. features/security-software/patch-vendor.sh:
    #     (a) keep CrOS EC charge-control HAL on redrix (has real /dev/cros_ec for 80% charge limit)
    #     (b) build & install standalone crosfp-redrix IFingerprint V3 AIDL HAL (/dev/cros_fp)
    sec_patch = os.path.join(base, "features", "security-software", "patch-vendor.sh")
    replace_once(
        sec_patch,
        '''for f in "$V/apex/com.google.android.hardware.biometrics.face.apex" \\
         "$V/etc/init/hal_desktop_charge_control_default.rc" \\
         "$V/etc/vintf/manifest/com.android.desktop.power.charge_control.xml"; do''',
        '''# redrix has a real ChromeOS EC (/dev/cros_ec), so keep EC charge-control HAL rc + VINTF
for f in "$V/apex/com.google.android.hardware.biometrics.face.apex"; do''',
        "features/security-software/patch-vendor.sh (keep redrix EC charge-control HAL)",
    )
    replace_once(
        sec_patch,
        'echo "   vendor: software Gatekeeper installed (+libs:${added:- none})"',
        r'''echo "   vendor: software Gatekeeper installed (+libs:${added:- none})"

# --- redrix standalone /dev/cros_fp IFingerprint V3 AIDL HAL (no Trusty IFingerGuard) ---
_fp_src="${REDRIX_FP_SRC:-/root/gbos/chromebook/fingerprint/crosfp_redrix_hal.cpp}"
_fp_cxx=$(ls /var/cache/churro/mesa/android-ndk-*/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android35-clang++ 2>/dev/null | head -1 || true)
if [ -f "$_fp_src" ] && [ -n "$_fp_cxx" ]; then
  _fp_bin="/var/cache/churro/android.hardware.biometrics.fingerprint-service.redrix"
  if [ ! -x "$_fp_bin" ] || [ "$_fp_src" -nt "$_fp_bin" ]; then
    "$_fp_cxx" -O2 -std=c++20 -Wall -Wextra -static-libstdc++ \
      "$_fp_src" -o "$_fp_bin" -lbinder_ndk -llog -ldl -pthread
  fi
  rm -f "$V/apex/com.android.hardware.fingerprint.crosfp.apex"
  install -m 0755 "$_fp_bin" "$V/bin/hw/android.hardware.biometrics.fingerprint-service.redrix"
  chown root:2000 "$V/bin/hw/android.hardware.biometrics.fingerprint-service.redrix"
  lbl "$V/bin/hw/android.hardware.biometrics.fingerprint-service.redrix" u:object_r:hal_fingerprint_default_exec:s0

  install -d -m 0755 -o root -g root "$V/etc/permissions"
  cat > "$V/etc/permissions/android.hardware.fingerprint.prebuilt.xml" <<'EOF'
<?xml version="1.0" encoding="utf-8"?>
<permissions>
    <feature name="android.hardware.fingerprint" />
</permissions>
EOF
  chown root:root "$V/etc/permissions/android.hardware.fingerprint.prebuilt.xml"
  chmod 0644 "$V/etc/permissions/android.hardware.fingerprint.prebuilt.xml"
  lbl "$V/etc/permissions/android.hardware.fingerprint.prebuilt.xml" u:object_r:vendor_configs_file:s0

  cat > "$V/etc/vintf/manifest/android.hardware.biometrics.fingerprint-service.redrix.xml" <<'EOF'
<manifest version="9.0" type="device">
    <hal format="aidl">
        <name>android.hardware.biometrics.fingerprint</name>
        <version>3</version>
        <fqname>IFingerprint/default</fqname>
    </hal>
</manifest>
EOF
  chown root:root "$V/etc/vintf/manifest/android.hardware.biometrics.fingerprint-service.redrix.xml"
  chmod 0644 "$V/etc/vintf/manifest/android.hardware.biometrics.fingerprint-service.redrix.xml"
  lbl "$V/etc/vintf/manifest/android.hardware.biometrics.fingerprint-service.redrix.xml" u:object_r:vendor_configs_file:s0

  cat > "$V/etc/init/android.hardware.biometrics.fingerprint-service.redrix.rc" <<'EOF'
service vendor.biometrics.fingerprint-service.redrix /vendor/bin/hw/android.hardware.biometrics.fingerprint-service.redrix
    interface aidl android.hardware.biometrics.fingerprint.IFingerprint/default
    class hal
    user system
    group system
    task_profiles ServiceCapacityLow

on post-fs-data
    mkdir /data/vendor/crosfp 0770 system system

on boot
    chown system system /dev/cros_fp
    chmod 0660 /dev/cros_fp
EOF
  chown root:root "$V/etc/init/android.hardware.biometrics.fingerprint-service.redrix.rc"
  chmod 0644 "$V/etc/init/android.hardware.biometrics.fingerprint-service.redrix.rc"
  lbl "$V/etc/init/android.hardware.biometrics.fingerprint-service.redrix.rc" u:object_r:vendor_configs_file:s0

  if [ -f "$V/etc/ueventd.rc" ] && ! grep -q '^/dev/cros_fp ' "$V/etc/ueventd.rc"; then
    printf '\n/dev/cros_fp              0660   system     system\n' >> "$V/etc/ueventd.rc"
  fi

  _S=$V/etc/selinux
  _VER=$(cat "$_S/plat_sepolicy_vers.txt")
  {
    echo "; redrix standalone crosfp fingerprint HAL"
    echo "(allow hal_fingerprint_default device_$_VER (chr_file (getattr open read write ioctl)))"
    echo "(allow hal_fingerprint_default vendor_data_file_$_VER (dir (getattr search open read write add_name remove_name create setattr)))"
    echo "(allow hal_fingerprint_default vendor_data_file_$_VER (file (getattr open read write create unlink rename setattr)))"
    for _t in cros_fp_device cros_ec_device crosfp_device; do
      if grep -q "(type $_t)" "$_S/vendor_sepolicy.cil" 2>/dev/null; then
        echo "(allow hal_fingerprint_default $_t (chr_file (getattr open read write ioctl)))"
      fi
    done
    for _d in crosfp_data_file vendor_crosfp_data_file fingerprint_vendor_data_file; do
      if grep -q "(type $_d)" "$_S/vendor_sepolicy.cil" 2>/dev/null; then
        echo "(allow hal_fingerprint_default $_d (dir (getattr search open read write add_name remove_name create setattr)))"
        echo "(allow hal_fingerprint_default $_d (file (getattr open read write create unlink rename setattr)))"
      fi
    done
  } >> "$_S/vendor_sepolicy.cil"
  rm -f "$_S"/precompiled_sepolicy "$_S"/precompiled_sepolicy.*.sha256
  echo "   vendor: crosfp-redrix IFingerprint V3 HAL compiled and installed (/dev/cros_fp)"
fi

# --- redrix ELAN2703 (04f3:323b) haptic touchpad light-tap & wiggle filter calibration ---
install -d -m 0755 -o root -g root "$V/usr/idc"
cat > "$V/usr/idc/Vendor_04f3_Product_323b.idc" <<'EOF'
# HP Elite Dragonfly Chromebook (redrix) ELAN2703 Haptic ForcePad
gestureProp.Pressure_Calibration_Offset = 30.0
gestureProp.Tap_Minimum_Pressure = 10.0
gestureProp.Compute_Surface_Area_from_Touch_Size_for_Haptic_Pads = 1
gestureProp.Custom_Haptic_Button_Force_Threshold_Down = 110.0
gestureProp.Custom_Haptic_Button_Force_Threshold_Up = 90.0

# Stationary wiggle filter (prevents slow-move drift/jitter on haptic ForcePads)
gestureProp.Stationary_Wiggle_Filter_Enabled = 1
gestureProp.Finger_Moving_Energy = 0.0008
gestureProp.Finger_Moving_Hysteresis = 0.0004
gestureProp.Max_Stationary_Move_Speed = 47
gestureProp.Max_Stationary_Move_Speed_Hysteresis = 1
gestureProp.Max_Stationary_Move_Suppress_Distance = 0.2
EOF
chown root:root "$V/usr/idc/Vendor_04f3_Product_323b.idc"
chmod 0644 "$V/usr/idc/Vendor_04f3_Product_323b.idc"
lbl "$V/usr/idc/Vendor_04f3_Product_323b.idc" u:object_r:vendor_configs_file:s0
echo "   vendor: installed redrix ELAN2703 haptic touchpad IDC calibration"''',
        "features/security-software/patch-vendor.sh (redrix crosfp IFingerprint V3 HAL)",
    )

    print("\n[ALL DONE] project-churro is now patched for zero-loop LXC + redrix stock depthcharge!")


if __name__ == "__main__":
    main()

