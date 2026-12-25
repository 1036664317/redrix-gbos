#!/bin/sh
# One-command installer for HP Elite Dragonfly (redrix) internal 256GB NVMe SSD.
# Run from the trampoline BusyBox rescue shell (Ctrl+U -> press any key within 3s):
#   install_to_ssd
#
# What it does:
#   1. Clones Googlebook OS partitions from USB (/dev/sda) to internal NVMe (/dev/nvme0n1)
#   2. Moves backup GPT to end of NVMe and stretches userdata (Partition 1) to 100% of SSD (~225 GiB)
#   3. Randomizes disk/partition GUIDs on NVMe (avoids UUID clash if USB drive is plugged in later)
#   4. Updates NVMe GBOS_BOOT/gbos_cmdline.txt with the new ESP PARTUUID and boot_source=internal

set -e

SRC="${1:-/dev/sda}"
DST="${2:-/dev/nvme0n1}"

if [ ! -b "$SRC" ]; then
  echo "[ERROR] Source USB disk not found: $SRC"
  exit 1
fi
if [ ! -b "$DST" ]; then
  echo "[ERROR] Target internal NVMe SSD not found: $DST"
  exit 1
fi

echo "======================================================"
echo "  Install Googlebook OS -> Internal NVMe SSD ($DST)"
echo "======================================================"
echo "  Source : $SRC"
echo "  Target : $DST (ALL DATA / ChromeOS ON $DST WILL BE ERASED!)"
echo ""
printf "Type YES to continue: "
read -r ans
if [ "$ans" != "YES" ]; then
  echo "[ABORTED]"
  exit 1
fi

# Find last occupied sector on source disk so we only copy the actual image (~26-28 GiB)
LAST_SEC="$(sgdisk -p "$SRC" | awk '$1 ~ /^[0-9]+$/ { if ($3 > m) m = $3 } END { print m + 0 }')"
if [ -z "$LAST_SEC" ] || [ "$LAST_SEC" -lt 1000000 ]; then
  echo "[ERROR] Could not read valid GPT partition table on $SRC"
  exit 1
fi
# Convert sectors (512B) to 4MiB blocks (+8 blocks margin)
BLOCKS=$(( (LAST_SEC * 512) / (4 * 1024 * 1024) + 8 ))
echo "[1/5] Cloning ~$((BLOCKS * 4)) MiB from $SRC to $DST (takes ~1-2 min)..."
dd if="$SRC" of="$DST" bs=4M count="$BLOCKS"
sync

echo "[2/5] Expanding GPT backup header and growing userdata (p1) to 100% of $DST..."
sgdisk -e "$DST" >/dev/null
UNUM="$(sgdisk -p "$DST" | awk '$NF == "userdata" {print $1; exit}')"
if [ -z "$UNUM" ]; then
  echo "[ERROR] userdata partition not found on $DST"
  exit 1
fi
USTART="$(sgdisk -i "$UNUM" "$DST" | awk -F': ' '/First sector/ {split($2,a," "); print a[1]}')"
UTYPE="$(sgdisk -i "$UNUM" "$DST" | awk -F': ' '/GUID code/ {split($2,a," "); print a[1]}')"
sgdisk -d "$UNUM" -n "${UNUM}:${USTART}:0" -t "${UNUM}:${UTYPE}" -c "${UNUM}:userdata" "$DST" >/dev/null

# Wipe userdata & metadata headers so Android formats the full expanded SSD on first boot
MNUM="$(sgdisk -p "$DST" | awk '$NF == "metadata" {print $1; exit}')"
echo "      Wiping userdata (p${UNUM}) and metadata (p${MNUM:-none}) headers for full-size format..."
dd if=/dev/zero of="${DST}p${UNUM}" bs=1M count=16 2>/dev/null || true
[ -n "$MNUM" ] && dd if=/dev/zero of="${DST}p${MNUM}" bs=1M count=4 2>/dev/null || true

echo "[3/5] Randomizing disk/partition GUIDs on $DST..."
sgdisk -G "$DST" >/dev/null
if command -v blockdev >/dev/null 2>&1; then
  blockdev --rereadpt "$DST" 2>/dev/null || true
fi
sleep 2

ESPN="$(sgdisk -p "$DST" | awk '$NF == "EFI-SYSTEM" {print $1; exit}')"
NEW_UUID="$(sgdisk -i "$ESPN" "$DST" | awk -F': ' '/unique GUID/ {print $2}' | tr '[:upper:]' '[:lower:]')"
if [ -z "$NEW_UUID" ]; then
  echo "[ERROR] Failed to read new EFI-SYSTEM PARTUUID on $DST"
  exit 1
fi
echo "      New NVMe ESP PARTUUID: $NEW_UUID"

echo "[4/5] Updating ${DST}p5 (GBOS_BOOT) gbos_cmdline.txt -> boot_source=internal..."
mkdir -p /mnt/ssd_boot
mount "${DST}p5" /mnt/ssd_boot
CMD="/mnt/ssd_boot/gbos_cmdline.txt"
if [ ! -f "$CMD" ]; then
  echo "[ERROR] $CMD not found on ${DST}p5!"
  umount /mnt/ssd_boot 2>/dev/null || true
  exit 1
fi
sed -i -E "s/androidboot\.boot_part_uuid=[^ ]+/androidboot.boot_part_uuid=${NEW_UUID}/g" "$CMD"
sed -i -E "s/androidboot\.boot_source=[^ ]+/androidboot.boot_source=internal/g" "$CMD"
echo "      Updated cmdline:"
cat "$CMD"
sync
umount /mnt/ssd_boot

echo "[5/5] Done!"
echo ""
echo "======================================================"
echo "  Googlebook OS installed to $DST (~225 GiB userdata)!"
echo "  Next: unplug USB drive, then run: reboot -f"
echo "  At the white screen, press Ctrl+D to boot from SSD."
echo "======================================================"


