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
