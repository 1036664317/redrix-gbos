#!/bin/bash
# Automatically build a minimal Linux 6.6 LTS kexec trampoline kernel for
# HP Elite Dragonfly (redrix) and sign it into out/trampoline.kpart.
# Works in unprivileged LXC (no loop device or mount required).
#
# Usage:
#   bash scripts/build_trampoline_kernel_auto.sh [--kver 6.6.68]

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT_DIR="${ROOT_DIR}/out"
BUILD_DIR="${OUT_DIR}/kernel_build"
KVER="6.6.68"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --kver)
      KVER="$2"
      shift 2
      ;;
    *)
      echo "[ERROR] Unknown argument: $1"
      exit 1
      ;;
  esac
done

mkdir -p "$BUILD_DIR"

echo "=== [1/4] Building embedded initramfs (busybox + kexec + trampoline/init) ==="
bash "${ROOT_DIR}/scripts/build_kexec_trampoline.sh"
INITRAMFS_GZ="${OUT_DIR}/trampoline_initramfs.cpio.gz"

echo "=== [2/4] Downloading Linux ${KVER} LTS kernel source ==="
TARBALL="${BUILD_DIR}/linux-${KVER}.tar.xz"
SRC_DIR="${BUILD_DIR}/linux-${KVER}"
KURL="https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-${KVER}.tar.xz"

if [[ ! -f "$TARBALL" ]]; then
  curl -fL --progress-bar -o "$TARBALL" "$KURL"
fi

if [[ ! -d "$SRC_DIR" ]]; then
  echo "[INFO] Extracting kernel tarball..."
  tar -xf "$TARBALL" -C "$BUILD_DIR"
fi

echo "=== [3/4] Configuring redrix kexec trampoline kernel (.config) ==="
cd "$SRC_DIR"
make x86_64_defconfig

SC="./scripts/config"
# Embedded initramfs (required by x86 stock depthcharge)
$SC --set-str CONFIG_INITRAMFS_SOURCE "$INITRAMFS_GZ"
$SC --enable CONFIG_BLK_DEV_INITRD
$SC --enable CONFIG_RD_GZIP
$SC --enable CONFIG_DEVTMPFS
$SC --enable CONFIG_DEVTMPFS_MOUNT

# Keep GPU and audio untouched in trampoline so kexec hands clean hardware to Googlebook OS
$SC --disable CONFIG_DRM_I915
$SC --disable CONFIG_SND_HDA_INTEL

# kexec jump support
$SC --enable CONFIG_KEXEC
$SC --enable CONFIG_KEXEC_FILE
$SC --enable CONFIG_KEXEC_JUMP

# Storage: Alder Lake xHCI USB3, NVMe (Sandisk SN530), SDHCI (GL9755)
$SC --enable CONFIG_USB_SUPPORT
$SC --enable CONFIG_USB
$SC --enable CONFIG_USB_PCI
$SC --enable CONFIG_USB_XHCI_HCD
$SC --enable CONFIG_USB_XHCI_PCI
$SC --enable CONFIG_USB_STORAGE
$SC --enable CONFIG_USB_UAS
$SC --enable CONFIG_BLK_DEV_SD
$SC --enable CONFIG_NVME_CORE
$SC --enable CONFIG_BLK_DEV_NVME
$SC --enable CONFIG_MMC
$SC --enable CONFIG_MMC_BLOCK
$SC --enable CONFIG_MMC_SDHCI
$SC --enable CONFIG_MMC_SDHCI_PCI

# Filesystems for GBOS_BOOT
$SC --enable CONFIG_EXT4_FS
$SC --enable CONFIG_VFAT_FS
$SC --enable CONFIG_EXFAT_FS
$SC --enable CONFIG_NLS_CODEPAGE_437
$SC --enable CONFIG_NLS_ISO8859_1
$SC --enable CONFIG_NLS_UTF8

# Framebuffer console via Coreboot Table (CB_TAG_FRAMEBUFFER -> simplefb)
$SC --enable CONFIG_GOOGLE_FIRMWARE
$SC --enable CONFIG_GOOGLE_COREBOOT_TABLE
$SC --enable CONFIG_FB
$SC --enable CONFIG_FB_SIMPLE
$SC --enable CONFIG_GOOGLE_FRAMEBUFFER_COREBOOT
$SC --enable CONFIG_FRAMEBUFFER_CONSOLE
$SC --enable CONFIG_FRAMEBUFFER_CONSOLE_DEFERRED_TAKEOVER
$SC --disable CONFIG_LOGO
$SC --enable CONFIG_VGA_CONSOLE
$SC --disable CONFIG_DRM_SIMPLEDRM

# Keyboard input (redrix internal i8042 AT keyboard + external USB HID)
$SC --enable CONFIG_SERIO
$SC --enable CONFIG_SERIO_I8042
$SC --enable CONFIG_KEYBOARD_ATKBD
$SC --enable CONFIG_HID
$SC --enable CONFIG_HID_GENERIC
$SC --enable CONFIG_USB_HID

# Speed up build & avoid GCC version -Werror / BTF issues on GitHub Actions
$SC --disable CONFIG_WERROR
$SC --disable CONFIG_DEBUG_INFO
$SC --disable CONFIG_DEBUG_INFO_BTF
$SC --disable CONFIG_MODULE_SIG
$SC --disable CONFIG_SOUND
$SC --disable CONFIG_WIRELESS
$SC --disable CONFIG_WLAN
$SC --disable CONFIG_BT

make olddefconfig

echo "=== [4/4] Compiling bzImage (-j$(nproc)) and signing with vbutil_kernel ==="
# GCC 15+ defaults to -std=gnu23 where bool/false are keywords; force -std=gnu11 for all targets (incl. realmode/boot)
KMAKE_ARGS=(CC="gcc -std=gnu11" HOSTCC="gcc -std=gnu11" KCFLAGS="-Wno-error")
if ! make -j"$(nproc)" "${KMAKE_ARGS[@]}" bzImage; then
  echo "[WARN] Parallel build failed; re-running single-threaded to print exact error:"
  make -j1 "${KMAKE_ARGS[@]}" bzImage
fi

BZIMAGE="${SRC_DIR}/arch/x86/boot/bzImage"
if [[ ! -f "$BZIMAGE" ]]; then
  echo "[ERROR] bzImage not found at: $BZIMAGE"
  exit 1
fi

cd "$ROOT_DIR"
bash "${ROOT_DIR}/scripts/build_kexec_trampoline.sh" --kernel "$BZIMAGE"

echo ""
echo "======================================================"
echo "[DONE] Trampoline kpart ready: ${OUT_DIR}/trampoline.kpart"
echo "Next, create a 640MB test USB image (no loop required):"
echo "  bash scripts/pack_usb_image.sh --size-mb 640 --out out/redrix_trampoline_test.img"
echo "======================================================"
