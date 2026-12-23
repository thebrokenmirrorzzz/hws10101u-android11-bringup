#!/usr/bin/env bash
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 android.hardware.health@2.1-service 2>&1 | tail -3
gfx=$OUT
ls -l "$gfx/system/vendor/bin/hw/android.hardware.health@2.1-service" 2>/dev/null
echo "== rc =="
cat "$gfx/system/vendor/etc/init/android.hardware.health@2.1-service.rc" 2>/dev/null
echo "== NEEDED =="
readelf -d "$gfx/system/vendor/bin/hw/android.hardware.health@2.1-service" 2>/dev/null | grep NEEDED
