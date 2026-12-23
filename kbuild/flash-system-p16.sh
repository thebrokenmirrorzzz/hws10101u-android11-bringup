#!/usr/bin/env bash
# Write the system image to p16 (mmcblk0p16, 2 GiB) through recovery adb.
#
# `adb shell dd < image` is not usable here: the old adbd puts the shell on a
# PTY and the line discipline mangles the binary stream (it echoed the image
# straight back to the terminal).  adb push is binary-safe, but /tmp is a
# 424 MB tmpfs, so the image goes in 100 MiB pieces, each verified by reading
# the partition back before the next piece is pushed.
#
# Two traps in reading the hash back: adb shell output carries CRLF, and dd's
# statistics go to stderr which adb merges into the same stream in no fixed
# order.  So dd's stderr is dropped on the device and the hash is picked out
# with a 32-hex-digit match instead of by line position.
set -euo pipefail

SRC=$HOME/lineage18.1/out/target/product/hws10101u/system.img
ADB=/mnt/d/platform-tool/adb.exe
DIR=/mnt/c/Users/guduy/AppData/Local/Temp/hws-sysflash
WIN='C:\Users\guduy\AppData\Local\Temp\hws-sysflash'
DEV=/dev/block/mmcblk0p16
BLK=4096
CHUNK=$((100 * 1024 * 1024))

h() { grep -oE '\b[0-9a-f]{32}\b' | head -n 1; }

mkdir -p "$DIR"
rm -f "$DIR"/*.img "$DIR"/c.bin

size=$(stat -c %s "$SRC")
pad=$(( (BLK - size % BLK) % BLK ))
total=$((size + pad))
n=$(( (total + CHUNK - 1) / CHUNK ))
echo "image=$size pad=$pad total=$total chunks=$n"

# Work on a zero-padded copy so every dd is whole blocks.
cp "$SRC" "$DIR/padded.img"
truncate -s "$total" "$DIR/padded.img"
want_total=$(md5sum < "$DIR/padded.img" | h)
echo "local padded md5=$want_total"

for ((i = 0; i < n; i++)); do
    off=$((i * CHUNK))
    want=$(( total - off < CHUNK ? total - off : CHUNK ))
    dd if="$DIR/padded.img" of="$DIR/c.bin" bs=$BLK skip=$((off / BLK)) \
       count=$((want / BLK)) status=none
    md5=$(md5sum < "$DIR/c.bin" | h)

    "$ADB" push "$WIN"'\c.bin' /tmp/c.bin >/dev/null
    "$ADB" shell "dd if=/tmp/c.bin of=$DEV bs=$BLK seek=$((off / BLK)) conv=notrunc \
                  2>/dev/null; sync; rm -f /tmp/c.bin" >/dev/null
    got=$("$ADB" shell "dd if=$DEV bs=$BLK skip=$((off / BLK)) count=$((want / BLK)) \
                       2>/dev/null | md5sum" | h)

    if [ "$got" = "$md5" ]; then
        echo "chunk $((i + 1))/$n off=$off bytes=$want ${md5:0:12} OK"
    else
        echo "chunk $((i + 1))/$n off=$off bytes=$want want=${md5:0:12} got=${got:0:12} MISMATCH" >&2
        exit 1
    fi
done

echo "all chunks verified, full read-back:"
got=$("$ADB" shell "dd if=$DEV bs=1M count=$((total / 1048576)) 2>/dev/null | md5sum" | h)
echo "device=$got"
if [ "$got" = "$want_total" ]; then
    echo "FULL READBACK OK"
else
    echo "FULL READBACK MISMATCH" >&2
    exit 1
fi
rm -f "$DIR/padded.img" "$DIR/c.bin"
echo done
