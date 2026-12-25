#!/bin/bash
# 在 HP Elite Dragonfly Chromebook (redrix) 的 ChromeOS 开发者模式 shell 中运行
# 用途：采集 redrix 硬件信息、SOF 音频固件、ALSA UCM、Wi-Fi 固件与内核配置
# 运行方式：sudo bash collect_redrix_info.sh [输出目录]

set -euo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "[错误] 请使用 sudo 运行此脚本：sudo bash $0"
  exit 1
fi

TIMESTAMP="$(date +%Y%m%d-%H%M%S)"
DEFAULT_OUT="/home/chronos/user/Downloads"
OUT_BASE="${1:-$DEFAULT_OUT}"
if [[ ! -d "$OUT_BASE" ]]; then
  OUT_BASE="/tmp"
fi

WORK_DIR="/tmp/redrix-hw-dump-${TIMESTAMP}"
ARCHIVE_PATH="${OUT_BASE}/redrix-hw-dump-${TIMESTAMP}.tar.gz"

mkdir -p "$WORK_DIR"/{sysinfo,firmware,audio,kernel}

echo "=== [1/4] 采集系统与固件引导状态 ==="
{
  echo "### date ###"; date
  echo "### uname ###"; uname -a
  echo "### crossystem ###"; crossystem 2>&1 || true
  echo "### lsb-release ###"; cat /etc/lsb-release 2>&1 || true
  echo "### cmdline ###"; cat /proc/cmdline 2>&1 || true
} > "$WORK_DIR/sysinfo/overview.txt"

lscpu > "$WORK_DIR/sysinfo/lscpu.txt" 2>&1 || true
lspci -nnk > "$WORK_DIR/sysinfo/lspci.txt" 2>&1 || true
lsusb -v > "$WORK_DIR/sysinfo/lsusb.txt" 2>&1 || lsusb > "$WORK_DIR/sysinfo/lsusb.txt" 2>&1 || true
lsmod > "$WORK_DIR/sysinfo/lsmod.txt" 2>&1 || true
dmesg > "$WORK_DIR/sysinfo/dmesg.txt" 2>&1 || true
lsblk -o NAME,SIZE,TYPE,FSTYPE,PARTTYPENAME,PARTLABEL,LABEL,UUID > "$WORK_DIR/sysinfo/lsblk.txt" 2>&1 || true

# 采集 I2C / HID / 输入设备信息（触控板 ELAN2703、触屏、传感器等）
{
  echo "=== I2C Devices ==="
  for d in /sys/bus/i2c/devices/*; do
    [[ -f "$d/name" ]] && echo "$(basename "$d"): $(cat "$d/name" 2>/dev/null || true)"
  done
  echo "=== Input Devices ==="
  cat /proc/bus/input/devices 2>&1 || true
} > "$WORK_DIR/sysinfo/input_i2c.txt"

# 采集音频卡与拓扑信息
{
  echo "=== /proc/asound/cards ==="
  cat /proc/asound/cards 2>&1 || true
  echo "=== aplay -l ==="
  aplay -l 2>&1 || true
  echo "=== arecord -l ==="
  arecord -l 2>&1 || true
} > "$WORK_DIR/audio/asound_info.txt"

# 采集当前内核配置（若启用了 /proc/config.gz）
if [[ -f /proc/config.gz ]]; then
  zcat /proc/config.gz > "$WORK_DIR/kernel/config.txt" 2>/dev/null || true
elif [[ -f "/boot/config-$(uname -r)" ]]; then
  cp "/boot/config-$(uname -r)" "$WORK_DIR/kernel/config.txt" || true
fi

echo "=== [2/4] 采集 Intel SOF 音频固件与拓扑 ==="
if [[ -d /lib/firmware/intel ]]; then
  mkdir -p "$WORK_DIR/firmware/intel"
  cp -a /lib/firmware/intel/sof* "$WORK_DIR/firmware/intel/" 2>/dev/null || true
  cp -a /lib/firmware/intel/ibt-* "$WORK_DIR/firmware/intel/" 2>/dev/null || true
fi

# 采集 MAX98390 DSM 校准与其它音频固件（如存在）
find /lib/firmware -maxdepth 3 \( -iname "*max98390*" -o -iname "*rt5682*" -o -iname "*redrix*" -o -iname "*brya*" \) \
  -exec cp -a --parents {} "$WORK_DIR/firmware/" \; 2>/dev/null || true

echo "=== [3/4] 采集 ALSA UCM 与 CRAS 音频配置 ==="
for p in /usr/share/alsa/ucm /usr/share/alsa/ucm2 /etc/cras; do
  if [[ -d "$p" ]]; then
    cp -a --parents "$p" "$WORK_DIR/audio/" 2>/dev/null || true
  fi
done

echo "=== [4/4] 打包输出 ==="
tar -czf "$ARCHIVE_PATH" -C /tmp "redrix-hw-dump-${TIMESTAMP}"
rm -rf "$WORK_DIR"

echo ""
echo "[完成] 已生成硬件与固件采集包："
echo "  $ARCHIVE_PATH"
echo ""
echo "当前引导标志检查："
echo "  dev_boot_usb         = $(crossystem dev_boot_usb 2>/dev/null || echo unknown)"
echo "  dev_boot_signed_only = $(crossystem dev_boot_signed_only 2>/dev/null || echo unknown)"
echo ""
echo "若尚未开启 U 盘自签名引导，请执行："
echo "  sudo crossystem dev_boot_usb=1 dev_boot_signed_only=0"

