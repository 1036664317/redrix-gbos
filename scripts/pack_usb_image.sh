#!/bin/bash
# Create a stock-depthcharge (Ctrl+U) bootable USB image for redrix.
# Pure userspace mode (no /dev/loop or mount required; works in unprivileged LXC).
#
# Partition 1: KERN-A (64MB, ChromeOS kernel GUID, cgpt priority 15) -> out/trampoline.kpart
# Partition 2: GBOS_BOOT (512MB, FAT32) -> gbos_kernel / gbos_initrd.img / gbos_cmdline.txt
#
# Usage:
#   bash scripts/pack_usb_image.sh [--size-mb 640] [--out out/redrix_trampoline_test.img]

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT_DIR="${ROOT_DIR}/out"
KPART="${OUT_DIR}/trampoline.kpart"
GBOS_BOOT_DIR="${OUT_DIR}/gbos_boot"
IMG_OUT="${OUT_DIR}/redrix_gbos_boot.img"
SIZE_MB=640

while [[ $# -gt 0 ]]; do
  case "$1" in
    --size-mb)
      SIZE_MB="$2"
      shift 2
      ;;
    --out)
      IMG_OUT="$2"
      shift 2
      ;;
    --gbos-boot-dir)
      GBOS_BOOT_DIR="$2"
      shift 2
      ;;
    *)
      echo "[ERROR] Unknown argument: $1"
      exit 1
      ;;
  esac
done

if [[ ! -f "$KPART" ]]; then
  echo "[ERROR] Missing trampoline kpart: $KPART"
  echo "Run: bash scripts/build_trampoline_kernel_auto.sh"
  exit 1
fi

P1_START=8192
P1_SECTORS=131072     # 64MB
P2_START=139264
P2_SECTORS=1048576    # 512MB
MIN_MB=$(( (P2_START + P2_SECTORS + 4096) * 512 / 1048576 + 1 ))

if [[ "$SIZE_MB" -lt "$MIN_MB" ]]; then
  echo "[INFO] Adjusting --size-mb from $SIZE_MB to ${MIN_MB} MB"
  SIZE_MB="$MIN_MB"
fi

echo "=== [1/4] Creating sparse disk image (${SIZE_MB} MB) ==="
mkdir -p "$(dirname "$IMG_OUT")"
truncate -s "${SIZE_MB}M" "$IMG_OUT"

echo "=== [2/4] Writing ChromeOS GPT layout with cgpt ==="
cgpt create "$IMG_OUT"
cgpt boot -p "$IMG_OUT"
cgpt add -i 1 -t kernel -b "$P1_START" -s "$P1_SECTORS" -l "KERN-A" -P 15 -T 5 -S 1 "$IMG_OUT"
cgpt add -i 2 -t data   -b "$P2_START" -s "$P2_SECTORS" -l "GBOS_BOOT" "$IMG_OUT"
cgpt show "$IMG_OUT"

echo "=== [3/4] Writing partitions (userspace, no loop) ==="
dd if="$KPART" of="$IMG_OUT" bs=512 seek="$P1_START" conv=notrunc status=progress

P2_IMG="$(mktemp "${OUT_DIR}/gbos_boot_part.XXXXXX.img")"
trap 'rm -f "$P2_IMG"' EXIT
truncate -s "$((P2_SECTORS * 512))" "$P2_IMG"
mkfs.vfat -F 32 -n "GBOS_BOOT" "$P2_IMG" >/dev/null

if [[ -d "$GBOS_BOOT_DIR" ]] && [[ -n "$(ls -A "$GBOS_BOOT_DIR" 2>/dev/null || true)" ]]; then
  if command -v mcopy >/dev/null 2>&1; then
    echo "[INFO] Copying files into GBOS_BOOT via mtools (mcopy)..."
    mcopy -i "$P2_IMG" -s "$GBOS_BOOT_DIR"/* ::/
  else
    echo "[ERROR] mcopy not found. Install mtools: sudo apt-get install -y mtools"
    exit 1
  fi
else
  echo "[INFO] $GBOS_BOOT_DIR is empty; created blank GBOS_BOOT partition (boots into rescue shell on Ctrl+U)."
fi

dd if="$P2_IMG" of="$IMG_OUT" bs=512 seek="$P2_START" conv=notrunc status=progress
sync

echo "=== [4/4] Done ==="
echo "[OK] Bootable USB image created: $IMG_OUT"
ls -lh "$IMG_OUT"
echo "Compress for download: gzip -k $IMG_OUT"
