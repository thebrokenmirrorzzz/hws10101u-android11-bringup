#!/usr/bin/env bash
# Rebuild the ramdisk first-stage init with the hws10101u diagnostic code.
# The module lives in the Make-based Android.mk and is only built when
# HWS10101U_P16_RO_DIAGNOSTIC=true is visible to make.
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
export HWS10101U_P16_RO_DIAGNOSTIC=true
m -j8 init_first_stage 2>&1 | tail -4
out=$OUT/ramdisk/init
ls -l "$out"
md5sum "$out"
grep -ac "formatting p22" "$out" || echo "WARNING: new string not found"
