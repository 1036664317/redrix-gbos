#!/system/bin/sh
# On-demand hardware CTM color preset applier for HP Elite Dragonfly Chromebook (BOE0A76)
# Runs via SurfaceFlinger 1015 (Intel i915 hardware CTM, zero GPU overhead) and exits immediately.

MODE="$(/system/bin/getprop persist.redrix.display.color)"

case "$MODE" in
  vivid)
    # s=1.10, neutral white point (1.00, 1.00, 1.00), Rec.709 luminance weights
    /system/bin/service call SurfaceFlinger 1015 i32 1 \
      f 1.0787 f -0.0213 f -0.0213 f 0.0 \
      f -0.0715 f 1.0285 f -0.0715 f 0.0 \
      f -0.0072 f -0.0072 f 1.0928 f 0.0 \
      f 0.0 f 0.0 f 0.0 f 1.0 >/dev/null 2>&1
    ;;
  warm)
    # s=1.02, gentle D65 warm white point (1.00, 0.985, 0.94)
    /system/bin/service call SurfaceFlinger 1015 i32 1 \
      f 1.0157 f -0.0042 f -0.0040 f 0.0 \
      f -0.0143 f 1.0047 f -0.0134 f 0.0 \
      f -0.0014 f -0.0014 f 0.9574 f 0.0 \
      f 0.0 f 0.0 f 0.0 f 1.0 >/dev/null 2>&1
    ;;
  cinema)
    # s=1.18, subtle warm cinema white point (1.00, 0.99, 0.96)
    /system/bin/service call SurfaceFlinger 1015 i32 1 \
      f 1.1417 f -0.0379 f -0.0367 f 0.0 \
      f -0.1287 f 1.0408 f -0.1236 f 0.0 \
      f -0.0130 f -0.0129 f 1.1203 f 0.0 \
      f 0.0 f 0.0 f 0.0 f 1.0 >/dev/null 2>&1
    ;;
  *)
    # srgb: disable custom CTM (native BOE0A76 factory sRGB)
    /system/bin/service call SurfaceFlinger 1015 i32 0 >/dev/null 2>&1
    ;;
esac

# Enforce persistent hardware CPU frequency caps (immune to PowerHAL touch/launch resets)
PMODE="$(/system/bin/getprop persist.redrix.power.mode)"
case "$PMODE" in
  powersave)
    P_MAX=1500000
    E_MAX=1800000
    ;;
  performance)
    P_MAX=4400000
    E_MAX=3300000
    ;;
  *)
    P_MAX=3000000
    E_MAX=2600000
    ;;
esac

for c in 0 1 2 3; do
  echo "$P_MAX" > "/sys/devices/system/cpu/cpu${c}/cpufreq/scaling_max_freq" 2>/dev/null || true
done
for c in 4 5 6 7 8 9 10 11; do
  echo "$E_MAX" > "/sys/devices/system/cpu/cpu${c}/cpufreq/scaling_max_freq" 2>/dev/null || true
done

