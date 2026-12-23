#!/usr/bin/env bash
# Rebuild only the HWC HAL module after a hwcomposer.cpp edit.
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j4 hwcomposer.default 2>&1 | tail -8
out=$OUT/system/vendor/lib/hw/hwcomposer.default.so
ls -l "$out"
md5sum "$out"
