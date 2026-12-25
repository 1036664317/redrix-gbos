#!/bin/bash
# Standalone, pure-userspace (zero loop, zero mount, zero churro.sh) assembler
# for HP Elite Dragonfly (redrix) Googlebook OS bootable USB/SSD image.
#
# Usage:
#   bash scripts/assemble_redrix_gbos_usb.sh \
#     --recovery-bin /root/gbos-redrix/lapis/android-desktop_signed_recovery_image.bin \
#     [--out out/redrix_googlebook_os.img]

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT_DIR="${ROOT_DIR}/out"
KPART="${OUT_DIR}/trampoline.kpart"
GBOS_BOOT_DIR="${OUT_DIR}/gbos_boot"
RECOVERY_BIN=""
IMG_OUT="${OUT_DIR}/redrix_googlebook_os.img"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --recovery-bin)
      RECOVERY_BIN="$2"
      shift 2
      ;;
    --out)
      IMG_OUT="$2"
      shift 2
      ;;
    *)
      echo "[ERROR] Unknown argument: $1"
      exit 1
      ;;
  esac
done

if [[ -z "$RECOVERY_BIN" || ! -f "$RECOVERY_BIN" ]]; then
  echo "[ERROR] Missing --recovery-bin file: ${RECOVERY_BIN:-<empty>}"
  exit 1
fi

if [[ ! -f "$KPART" ]]; then
  echo "[ERROR] Missing trampoline kpart: $KPART"
  echo "Run: bash scripts/build_trampoline_kernel_auto.sh"
  exit 1
fi

for cmd in cgpt sgdisk mkfs.vfat mcopy lz4 cpio python3; do
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "[ERROR] Missing required tool: $cmd"
    exit 1
  fi
done

echo "=== [1/6] Extracting boot_a / init_boot_a / vendor_boot_a ==="
python3 "${ROOT_DIR}/scripts/extract_gpt_partitions.py" \
  --image "$RECOVERY_BIN" \
  --out-dir "${OUT_DIR}/lapis_parts" \
  --extract boot_a init_boot_a vendor_boot_a

echo "=== [2/6] Extracting kernel and patching fstab/initrd (skip recovery, 4-byte aligned) ==="
python3 "${ROOT_DIR}/scripts/unpack_android_boot.py" \
  --boot "${OUT_DIR}/lapis_parts/boot_a.img" \
  --init-boot "${OUT_DIR}/lapis_parts/init_boot_a.img" \
  --vendor-boot "${OUT_DIR}/lapis_parts/vendor_boot_a.img" \
  --out-dir "$GBOS_BOOT_DIR"

python3 "${ROOT_DIR}/scripts/patch_gbos_initrd.py" \
  --vendor-boot "${OUT_DIR}/lapis_parts/vendor_boot_a.img" \
  --init-boot "${OUT_DIR}/lapis_parts/init_boot_a.img" \
  --out "${GBOS_BOOT_DIR}/gbos_initrd.img"

echo "=== [3/6] Generating standalone redrix gbos_cmdline.txt ==="
cat > "${GBOS_BOOT_DIR}/gbos_cmdline.txt" <<'EOF'
console=tty0 loglevel=7 console_msg_format=syslog log_buf_len=1M root=/dev/ram0 firmware_class.path=/vendor/firmware cgroup_disable=pressure fscrypto.num_prealloc_crypto_pages=2048 sched_proxy_exec=1 proc_mem.force_override=ptrace binder.impl=rust no_console_suspend cpufreq.default_governor=performance ia32_emulation=false vsyscall=none efi_pstore.pstore_disable=1 iommu.passthrough=1 intel_iommu=igfx_off module_blacklist=cros_ec_debugfs,spi_intel,spi_intel_pci,tpm,tpm_tis,tpm_tis_core,tpm_crb,tpm_tis_spi,tpm_tis_i2c_cr50,intel_vpu i915.force_probe=!46a8 xe.force_probe=46a8 xe.enable_dpt=0 androidboot.hardware.platform=android-desktop androidboot.hardware=android-desktop androidboot.load_modules_parallel=true androidboot.slot_suffix=_a androidboot.force_normal_boot=1 androidboot.verifiedbootstate=orange androidboot.vbmeta.device_state=unlocked androidboot.veritymode=enforcing androidboot.serialno=REDRIX0001 androidboot.selinux=permissive androidboot.boot_devices=pci0000:00/0000:00:14.0,pci0000:00/0000:00:0d.0,pci0000:00/0000:00:1d.0/0000:58:00.0
EOF
echo "[OK] Wrote ${GBOS_BOOT_DIR}/gbos_cmdline.txt"

echo "=== [4/6] Copying base recovery image ==="
mkdir -p "$(dirname "$IMG_OUT")"
cp --sparse=always "$RECOVERY_BIN" "$IMG_OUT"

echo "=== [5/6] Patching vbmeta_a flags, A/B slot attributes, KERN-A and GBOS_BOOT ==="
P2_START="$(cgpt show -i 2 -b "$IMG_OUT")"
P5_START="$(cgpt show -i 5 -b "$IMG_OUT")"
P5_SIZE="$(cgpt show -i 5 -s "$IMG_OUT")"
VA_NUM="$(sgdisk -p "$IMG_OUT" | awk '$NF == "vbmeta_a" {print $1; exit}')"
VB_NUM="$(sgdisk -p "$IMG_OUT" | awk '$NF == "vbmeta_b" {print $1; exit}')"
VA_START="$(cgpt show -i "$VA_NUM" -b "$IMG_OUT")"

# Disable AVB hashtree + verification in vbmeta_a header (offset 120 = 0x00000003)
printf '\x00\x00\x00\x03' | dd of="$IMG_OUT" bs=1 seek=$((VA_START * 512 + 120)) conv=notrunc status=none
# Mark slot A active + successful, clear slot B (recovery images ship with slot B marked)
for b in 48 49 50 51 52 53 54 55 56; do sgdisk -A "${VB_NUM}:clear:${b}" "$IMG_OUT" >/dev/null; done
for b in 48 49 50 51 56; do sgdisk -A "${VA_NUM}:set:${b}" "$IMG_OUT" >/dev/null; done

# Write Protective MBR and inject redrix trampoline into Partition 2 (KERN-A)
cgpt boot -p "$IMG_OUT"
cgpt add -i 2 -P 15 -T 5 -S 1 "$IMG_OUT"
cgpt add -i 4 -P 0  -T 0 -S 0 "$IMG_OUT"
dd if="$KPART" of="$IMG_OUT" bs=512 seek="$P2_START" conv=notrunc status=progress

# Format Partition 5 (ROOT-B) as FAT32 GBOS_BOOT with Basic Data GUID (0700) for Windows visibility
sgdisk -t 5:0700 -c 5:GBOS_BOOT "$IMG_OUT" >/dev/null
P5_IMG="$(mktemp "${OUT_DIR}/gbos_boot_p5.XXXXXX.img")"
trap 'rm -f "$P5_IMG"' EXIT
truncate -s "$((P5_SIZE * 512))" "$P5_IMG"
mkfs.vfat -F 32 -n "GBOS_BOOT" "$P5_IMG" >/dev/null
mcopy -i "$P5_IMG" \
  "${GBOS_BOOT_DIR}/gbos_kernel" \
  "${GBOS_BOOT_DIR}/gbos_initrd.img" \
  "${GBOS_BOOT_DIR}/gbos_cmdline.txt" ::/
dd if="$P5_IMG" of="$IMG_OUT" bs=512 seek="$P5_START" conv=notrunc status=progress
sync

echo "=== [6/6] Done ==="
ls -lh "$IMG_OUT"
echo "[NEXT] Compress with: zstd -T0 -3 -f ${IMG_OUT} -o ${IMG_OUT}.zst"
