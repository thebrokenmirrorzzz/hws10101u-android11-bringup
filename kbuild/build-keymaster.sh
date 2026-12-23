#!/usr/bin/env bash
# Build the AOSP default (software) keymaster HAL service and report its deps.
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 android.hardware.keymaster@4.0-service 2>&1 | tail -6
out=$OUT/system/vendor/bin/hw/android.hardware.keymaster@4.0-service
ls -l "$out"
readelf -d "$out" | grep NEEDED
