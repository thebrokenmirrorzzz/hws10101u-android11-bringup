#!/usr/bin/env bash
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 android.hardware.health@2.1-impl android.hardware.health@2.0-impl 2>&1 | tail -3
gfx=$OUT
for f in system/vendor/lib/hw/android.hardware.health@2.1-impl.so \
         system/vendor/lib/hw/android.hardware.health@2.0-impl.so \
         system/lib/hw/android.hardware.health@2.1-impl.so \
         system/lib/hw/android.hardware.health@2.0-impl.so; do
    [ -e "$gfx/$f" ] && stat -c "%y %10s %n" "$gfx/$f"
done
echo "== 2.1 impl NEEDED =="
readelf -d "$gfx/system/vendor/lib/hw/android.hardware.health@2.1-impl.so" 2>/dev/null | grep NEEDED
