#!/bin/bash
# Install build dependencies on Ubuntu/Debian (LXC / Server / WSL2)
# Usage: sudo bash scripts/wsl2_setup_deps.sh

set -euo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "[ERROR] Please run with sudo: sudo bash $0"
  exit 1
fi

echo "=== [1/3] Checking host environment and disk space ==="
uname -a
AVAIL_GB=$(df -BG --output=avail . | tail -n 1 | tr -dc '0-9')
echo "[INFO] Available disk space in current directory: ${AVAIL_GB} GB (recommended >= 60 GB)"
if [[ "${AVAIL_GB:-0}" -lt 40 ]]; then
  echo "[WARN] Less than 40 GB free; unpacking a ~19 GB recovery image may run out of space."
fi

echo "=== [2/3] Installing toolchain and userspace image packages ==="
apt-get update
apt-get install -y \
  vboot-kernel-utils \
  cgpt \
  gdisk \
  parted \
  dosfstools \
  mtools \
  e2fsprogs \
  erofs-utils \
  android-sdk-libsparse-utils \
  lz4 \
  cpio \
  gzip \
  xz-utils \
  busybox-static \
  kexec-tools \
  python3 \
  python3-pip \
  curl \
  wget \
  unzip \
  git \
  build-essential \
  bc \
  bison \
  flex \
  libssl-dev \
  libelf-dev \
  libncurses-dev

echo "=== [3/3] Verifying required tools and ChromeOS devkeys ==="
for cmd in vbutil_kernel futility cgpt sgdisk kexec busybox python3 simg2img mcopy mkfs.vfat; do
  if command -v "$cmd" >/dev/null 2>&1; then
    echo "  [OK] $cmd -> $(command -v "$cmd")"
  else
    echo "  [MISSING] $cmd"
  fi
done

if [[ -f /usr/share/vboot/devkeys/kernel.keyblock && -f /usr/share/vboot/devkeys/kernel_data_key.vbprivk ]]; then
  echo "  [OK] ChromeOS devkeys found (/usr/share/vboot/devkeys/)"
else
  echo "  [WARN] ChromeOS devkeys not found in /usr/share/vboot/devkeys/"
fi

if [[ -e /dev/loop-control ]]; then
  echo "  [OK] /dev/loop-control is available."
else
  echo "  [INFO] /dev/loop-control not present (normal in unprivileged LXC; userspace mode will be used)."
fi

echo ""
echo "[DONE] Dependency setup complete."
