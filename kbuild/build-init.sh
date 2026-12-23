#!/usr/bin/env bash
# Rebuild the first-stage init (ramdisk init) after editing the hws10101u code.
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 init 2>&1 | tail -4
out=$OUT/ramdisk/init
ls -l "$out"
md5sum "$out"
