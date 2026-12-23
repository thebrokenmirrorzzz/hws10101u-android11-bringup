#!/usr/bin/env bash
# Write a raw (already unsparsed) image to p16 through recovery adb.
#
# Usage: flash-system-p16.sh /path/to/raw.img
#
# Two things learned the hard way:
#   * out/target/product/*/system.img is an Android **sparse** image; writing it
#     raw puts the sparse container on the partition and it cannot boot.  Run
#     simg2img first and check for the ext4 magic 53ef at offset 1080.
#   * `adb shell dd < image` goes through a PTY and mangles binary; adb push is
#     binary-safe, so each 100 MiB piece is pushed to /tmp and dd'ed from there.
set -euo pipefail

SRC=${1:?usage: flash-system-p16.sh <raw.img>}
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
echo "src=$SRC size=$size pad=$pad total=$total chunks=$n"

for ((i = 0; i < n; i++)); do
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

    "$ADB" push "$WIN"'\c.bin' /tmp/c.bin >/dev/null
    "$ADB" shell "dd if=/tmp/c.bin of=$DEV bs=$BLK seek=$((off / BLK)) conv=notrunc \
                  2>/dev/null; sync; rm -f /tmp/c.bin" >/dev/null
    got=$("$ADB" shell "dd if=$DEV bs=$BLK skip=$((off / BLK)) count=$((want / BLK)) \
                       2>/dev/null | md5sum" | h)

    if [ "$got" = "$md5" ]; then
        echo "chunk $((i + 1))/$n off=$off bytes=$want ${md5:0:12} OK"
    else
        echo "chunk $((i + 1))/$n off=$off want=${md5:0:12} got=${got:0:12} MISMATCH" >&2
        exit 1
    fi
done

rm -f "$DIR"/c.bin
echo "all $n chunks verified"
