#!/usr/bin/env bash
# Re-verify all of p16 in 100 MiB pieces.  The single 1 GiB `dd | md5sum` read
# did not agree even though every 100 MiB chunk did, which points at the big
# pipe being cut short rather than at the data.
set -uo pipefail
ADB=/mnt/d/platform-tool/adb.exe
D=/mnt/c/Users/guduy/AppData/Local/Temp/hws-sysflash
DEV=/dev/block/mmcblk0p16
BLK=4096
CHUNK=$((100 * 1024 * 1024))
h() { grep -oE '[0-9a-f]{32}' | head -n 1; }

total=$(stat -c %s "$D/padded.img")
n=$(( (total + CHUNK - 1) / CHUNK ))
bad=0
for ((i = 0; i < n; i++)); do
    off=$((i * CHUNK))
    want=$(( total - off < CHUNK ? total - off : CHUNK ))
    l=$(dd if="$D/padded.img" bs=$BLK skip=$((off / BLK)) count=$((want / BLK)) \
          status=none | md5sum | h)
    d=$("$ADB" shell "dd if=$DEV bs=$BLK skip=$((off / BLK)) count=$((want / BLK)) \
                      2>/dev/null | md5sum" | h)
    if [ "$l" = "$d" ]; then
        echo "piece $((i + 1))/$n ${l:0:12} OK"
    else
        echo "piece $((i + 1))/$n local=${l:0:12} device=${d:0:12} MISMATCH" >&2
        bad=$((bad + 1))
    fi
done
echo "mismatched pieces: $bad"
