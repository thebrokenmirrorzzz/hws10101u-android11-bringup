#!/usr/bin/env bash
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 android.hardware.audio@2.0-impl 2>&1 | tail -3
gfx=$OUT
for f in system/vendor/lib/hw/android.hardware.audio@2.0-impl.so \
         system/lib/android.hardware.audio@2.0.so \
         system/lib/android.hardware.audio.common@2.0.so \
         system/lib/android.hardware.audio.common@2.0-util.so \
         system/lib/android.hardware.audio.common-util.so; do
    [ -e "$gfx/$f" ] && stat -c "%y %10s %n" "$gfx/$f"
done
