#!/bin/bash
# Build embedded initramfs (out/trampoline_initramfs.cpio.gz) and optionally
# sign bzImage with ChromeOS devkeys into out/trampoline.kpart.
#
# Usage:
#   Step 1 (initramfs only):
#     bash scripts/build_kexec_trampoline.sh
#   Step 2 (sign bzImage that embeds the initramfs):
#     bash scripts/build_kexec_trampoline.sh --kernel /path/to/bzImage

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT_DIR="${ROOT_DIR}/out"
STAGE_DIR="${OUT_DIR}/initramfs_root"
INITRAMFS_OUT="${OUT_DIR}/trampoline_initramfs.cpio.gz"
KPART_OUT="${OUT_DIR}/trampoline.kpart"

KERNEL_IMG=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --kernel)
      KERNEL_IMG="$2"
      shift 2
      ;;
    *)
      echo "[ERROR] Unknown argument: $1"
      exit 1
      ;;
  esac
done

mkdir -p "$OUT_DIR"

echo "=== [1/2] Building kexec trampoline initramfs ==="
rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR"/{bin,sbin,etc,proc,sys,dev,mnt/boot,lib,lib64,usr/bin,usr/sbin}

BUSYBOX_BIN="$(command -v busybox || true)"
KEXEC_BIN="$(command -v kexec || true)"

if [[ -z "$BUSYBOX_BIN" ]]; then
  echo "[ERROR] busybox not found. Run: sudo bash scripts/wsl2_setup_deps.sh"
  exit 1
fi
if [[ -z "$KEXEC_BIN" ]]; then
  echo "[ERROR] kexec not found. Run: sudo bash scripts/wsl2_setup_deps.sh"
  exit 1
fi

cp "$BUSYBOX_BIN" "$STAGE_DIR/bin/busybox"
chmod +x "$STAGE_DIR/bin/busybox"

for app in sh ash mount umount mkdir ls cat tr sleep sync dmesg echo clear poweroff reboot grep sed awk head tail dd cut wc gzip gunzip zcat sha256sum mv rm cp stat expr seq printf usleep basename dirname readlink find tee cmp stty; do
  ln -sf busybox "$STAGE_DIR/bin/$app"
done

copy_with_libs() {
  local bin_path="$1"
  local dest_path="$2"
  cp "$bin_path" "$STAGE_DIR$dest_path"
  chmod +x "$STAGE_DIR$dest_path"
  (ldd "$bin_path" 2>/dev/null || true) | (grep -oE '/[^[:space:]]+' || true) | while read -r lib; do
    if [[ -f "$lib" ]]; then
      mkdir -p "$STAGE_DIR$(dirname "$lib")"
      cp -L "$lib" "$STAGE_DIR$lib"
    fi
  done
}

copy_with_libs "$KEXEC_BIN" "/sbin/kexec"

BLKID_BIN="$(command -v blkid || true)"
if [[ -n "$BLKID_BIN" ]]; then
  copy_with_libs "$BLKID_BIN" "/sbin/blkid"
fi

SGDISK_BIN="$(command -v sgdisk || true)"
if [[ -n "$SGDISK_BIN" ]]; then
  copy_with_libs "$SGDISK_BIN" "/sbin/sgdisk"
fi

BLOCKDEV_BIN="$(command -v blockdev || true)"
if [[ -n "$BLOCKDEV_BIN" ]]; then
  copy_with_libs "$BLOCKDEV_BIN" "/sbin/blockdev"
fi

# Bundle static HDiffPatch hpatchz for binary delta OTA (super_hpatch)
HPATCHZ_BIN="${ROOT_DIR}/tools/bin/hpatchz"
if [[ ! -x "$HPATCHZ_BIN" ]]; then
  HPATCHZ_BIN="$(command -v hpatchz || true)"
fi
if [[ -z "$HPATCHZ_BIN" || ! -x "$HPATCHZ_BIN" ]]; then
  echo "[INFO] Fetching static HDiffPatch v5.1.3 hpatchz (x86_64)..."
  mkdir -p "${ROOT_DIR}/tools/bin"
  TMP_HDP="$(mktemp -d)"
  if curl -fsSL "https://github.com/sisong/HDiffPatch/releases/download/v5.1.3/hdiffpatch_v5.1.3_bin_linux64.zip" -o "$TMP_HDP/hdp.zip" && \
     unzip -qo "$TMP_HDP/hdp.zip" -d "$TMP_HDP"; then
    cp "$(find "$TMP_HDP" -name hpatchz -type f | head -n 1)" "${ROOT_DIR}/tools/bin/hpatchz"
    cp "$(find "$TMP_HDP" -name hdiffz -type f | head -n 1)" "${ROOT_DIR}/tools/bin/hdiffz"
    chmod +x "${ROOT_DIR}/tools/bin/hpatchz" "${ROOT_DIR}/tools/bin/hdiffz"
    HPATCHZ_BIN="${ROOT_DIR}/tools/bin/hpatchz"
  fi
  rm -rf "$TMP_HDP"
fi
if [[ -n "$HPATCHZ_BIN" && -x "$HPATCHZ_BIN" ]]; then
  copy_with_libs "$HPATCHZ_BIN" "/bin/hpatchz"
  echo "[OK] Bundled hpatchz into trampoline initramfs"
else
  echo "[WARN] hpatchz not available; super_hpatch delta OTA disabled in this trampoline build"
fi

if [[ -f "${ROOT_DIR}/trampoline/install_to_ssd.sh" ]]; then
  sed 's/\r$//' "${ROOT_DIR}/trampoline/install_to_ssd.sh" > "$STAGE_DIR/sbin/install_to_ssd"
  chmod +x "$STAGE_DIR/sbin/install_to_ssd"
fi

if [[ ! -f "$STAGE_DIR/lib64/ld-linux-x86-64.so.2" ]]; then
  if [[ -f /lib64/ld-linux-x86-64.so.2 ]]; then
    mkdir -p "$STAGE_DIR/lib64"
    cp -L /lib64/ld-linux-x86-64.so.2 "$STAGE_DIR/lib64/ld-linux-x86-64.so.2"
  fi
fi

sed 's/\r$//' "${ROOT_DIR}/trampoline/init" > "$STAGE_DIR/init"
chmod +x "$STAGE_DIR/init"

(
  cd "$STAGE_DIR"
  find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "$INITRAMFS_OUT"
)
echo "[OK] Trampoline initramfs generated: $INITRAMFS_OUT"

if [[ -z "$KERNEL_IMG" ]]; then
  echo "[INFO] Pass --kernel /path/to/bzImage to sign into out/trampoline.kpart."
  exit 0
fi

echo "=== [2/2] Signing ChromeOS kernel partition with vbutil_kernel ==="
if [[ ! -f "$KERNEL_IMG" ]]; then
  echo "[ERROR] Kernel image not found: $KERNEL_IMG"
  exit 1
fi

KEYBLOCK="/usr/share/vboot/devkeys/kernel.keyblock"
SIGNPRIV="/usr/share/vboot/devkeys/kernel_data_key.vbprivk"
if [[ ! -f "$KEYBLOCK" || ! -f "$SIGNPRIV" ]]; then
  echo "[ERROR] ChromeOS devkeys missing. Install vboot-kernel-utils."
  exit 1
fi

CMDLINE_FILE="${OUT_DIR}/trampoline_cmdline.txt"
cat > "$CMDLINE_FILE" <<'EOF'
console=tty0 quiet loglevel=0 vt.global_cursor_default=0 rootwait rw gpt
EOF

DUMMY_BL="${OUT_DIR}/dummy_bootloader.bin"
dd if=/dev/zero of="$DUMMY_BL" bs=512 count=1 status=none

vbutil_kernel \
  --pack "$KPART_OUT" \
  --keyblock "$KEYBLOCK" \
  --signprivate "$SIGNPRIV" \
  --version 1 \
  --vmlinuz "$KERNEL_IMG" \
  --bootloader "$DUMMY_BL" \
  --config "$CMDLINE_FILE" \
  --arch x86_64

echo "[OK] Signed ChromeOS kernel partition ready: $KPART_OUT"
ls -lh "$KPART_OUT"

