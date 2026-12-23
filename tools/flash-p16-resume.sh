#!/usr/bin/env bash
# Resume writing a raw system image to p16 through recovery adb.
# Usage: flash-p16-resume.sh <raw.img> [start_chunk_zero_based]
#
# Unlike flash-system-p16.sh this keeps going through transient adb
# disconnects (push/dd are retried) and starts at an arbitrary 100 MiB chunk.
# Every chunk is still verified by reading it back from the device.
set -uo pipefail

SRC=${1:?usage: flash-p16-resume.sh <raw.img> [start_chunk]}
START=${2:-0}
ADB=/mnt/d/platform-tool/adb.exe
DIR=/mnt/c/Users/guduy/AppData/Local/Temp/hws-sysflash
WIN='C:\Users\guduy\AppData\Local\Temp\hws-sysflash'
DEV=/dev/block/mmcblk0p16
BLK=4096
CHUNK=$((100 * 1024 * 1024))
h() { grep -oE '[0-9a-f]{32}' | head -n 1; }

mkdir -p "$DIR"
rm -f "$DIR"/c.bin

size=$(stat -c %s "$SRC")
pad=$(( (BLK - size % BLK) % BLK ))
total=$((size + pad))
n=$(( (total + CHUNK - 1) / CHUNK ))
echo "src=$SRC size=$size total=$total chunks=$n start=$START"

for ((i = START; i < n; i++)); do
    off=$((i * CHUNK))
    want=$(( total - off < CHUNK ? total - off : CHUNK ))
    real=$(( size - off < want ? (size - off > 0 ? size - off : 0) : want ))

    dd if="$SRC" of="$DIR/c.bin" bs=$BLK skip=$((off / BLK)) \
       count=$((real / BLK)) status=none
    if [ $((real % BLK)) -ne 0 ]; then
        dd if="$SRC" bs=1 skip=$((off + real / BLK * BLK)) status=none \
           count=$((real % BLK)) >> "$DIR/c.bin"
    fi
    if [ "$real" -lt "$want" ]; then
        dd if=/dev/zero bs=1 count=$((want - real)) status=none >> "$DIR/c.bin"
    fi
    md5=$(md5sum < "$DIR/c.bin" | h)

    ok=0
    for try in 1 2 3 4; do
        if "$ADB" push "$WIN"'\c.bin' /tmp/c.bin >/dev/null 2>&1; then
            if "$ADB" shell "dd if=/tmp/c.bin of=$DEV bs=$BLK seek=$((off / BLK)) conv=notrunc 2>/dev/null; sync; rm -f /tmp/c.bin" >/dev/null 2>&1; then
                ok=1
                break
            fi
        fi
        echo "chunk $((i + 1))/$n push/dd retry $try"
        sleep 3
    done
    if [ "$ok" -ne 1 ]; then
        echo "chunk $((i + 1))/$n unable to write after retries" >&2
        exit 1
    fi

    got=""
    for try in 1 2 3; do
        got=$("$ADB" shell "dd if=$DEV bs=$BLK skip=$((off / BLK)) count=$((want / BLK)) 2>/dev/null | md5sum" 2>/dev/null | h)
        [ "$got" = "$md5" ] && break
        echo "chunk $((i + 1))/$n verify retry $try"
        sleep 3
    done

    if [ "$got" = "$md5" ]; then
        echo "chunk $((i + 1))/$n off=$off bytes=$want ${md5:0:12} OK"
    else
        echo "chunk $((i + 1))/$n off=$off want=${md5:0:12} got=${got:0:12} MISMATCH" >&2
        exit 1
    fi
done

rm -f "$DIR"/c.bin
echo "all chunks from $START to $((n - 1)) verified"
