#!/usr/bin/env bash
# Build the pieces needed for a working (stub) Android 11 audio HAL stack:
#   * android.hardware.audio.service - HIDL IDevicesFactory host (vendor)
#   * android.hardware.audio@6.0-impl  - legacy-HAL wrapper used passthrough
#   * audio.primary.default          - the AOSP stub legacy audio HAL
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 android.hardware.audio.service android.hardware.audio@6.0-impl audio.primary.default 2>&1 | tail -6
gfx=$OUT
for f in system/vendor/bin/hw/android.hardware.audio.service \
         system/vendor/lib/hw/android.hardware.audio@6.0-impl.so \
         system/lib/hw/audio.primary.default.so \
         system/vendor/lib/hw/audio.primary.default.so; do
    [ -e "$gfx/$f" ] && ls -l "$gfx/$f"
done
echo "== rc =="
find "$gfx" -name "android.hardware.audio.service.rc" | head -2
echo "== impl deps =="
readelf -d "$gfx/system/vendor/lib/hw/android.hardware.audio@6.0-impl.so" 2>/dev/null | grep NEEDED | head -14
