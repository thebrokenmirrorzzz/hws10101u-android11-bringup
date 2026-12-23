#!/usr/bin/env bash
# Rebuild only the legacy gralloc HAL module after a framebuffer.cpp edit.
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 gralloc.default 2>&1 | tail -8
out=$OUT/system/vendor/lib/hw/gralloc.default.so
ls -l "$out"
md5sum "$out"
