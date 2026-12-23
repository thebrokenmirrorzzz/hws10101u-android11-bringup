#!/usr/bin/env bash
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 android.hardware.lights-service.example 2>&1 | tail -3
out=$OUT/system/vendor/bin/hw/android.hardware.lights-service.example
ls -l "$out"
md5sum "$out"
