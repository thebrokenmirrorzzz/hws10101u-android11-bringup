#!/usr/bin/env bash
set -eo pipefail
cd /home/thebrokenmirror/lineage18.1
source build/envsetup.sh >/dev/null
lunch lineage_hws10101u-userdebug >/dev/null
m -j8 services 2>&1 | tail -5
out=$OUT/system/framework/services.jar
ls -l "$out"
md5sum "$out"
