#!/usr/bin/env bash
# Write the p15 graphics payload and the p11 boot image from recovery adb.
#
# Boot v347 (fastboot would also work): nav-bar RROs unshadowed + fixed crash
# probe.  Payload17: Mesa with the A1/A2 fence fixes.
#
# `adb shell dd < image` is unusable on this recovery (old adbd puts the shell
# on a PTY and the line discipline mangles the stream).  adb push is
# binary-safe; /tmp is a 424 MB tmpfs, so the 96 MB payload and the 7 MB boot
# image both fit.  Every window is read back and md5-checked.
set -euo pipefail

ADB=/mnt/d/platform-tool/adb.exe
SRC=/mnt/c/Users/guduy/Documents/MyProject/MediaPad\ 10\ FHD\ s10-101u/platform-tool/k319
DIR=/mnt/c/Users/guduy/AppData/Local/Temp/hws-payload17
WIN='C:\Users\guduy\AppData\Local\Temp\hws-payload17'
PAYLOAD=$SRC/cache-payload17.img
BOOT=$SRC/boot-ack54-los18-v347.img
P15=/dev/block/mmcblk0p15
P11=/dev/block/mmcblk0p11

h() { grep -oE '\b[0-9a-f]{32}\b' | head -n 1; }

[[ -f $PAYLOAD ]] || { echo "missing $PAYLOAD" >&2; exit 1; }
[[ -f $BOOT ]] || { echo "missing $BOOT" >&2; exit 1; }

mkdir -p "$DIR"
rm -f "$DIR"/*.img
cp "$PAYLOAD" "$DIR/cache-payload17.img"
cp "$BOOT" "$DIR/boot-ack54-los18-v347.img"

echo "payload: $(stat -c %s "$PAYLOAD") bytes md5 $(md5sum < "$PAYLOAD" | h)"
echo "boot   : $(stat -c %s "$BOOT") bytes md5 $(md5sum < "$BOOT" | h)"

"$ADB" wait-for-device
"$ADB" shell "getprop ro.build.version.sdk" | tr -d '\r' | sed 's/^/recovery sdk=/'

# ---- p15 payload, 96 MiB, verified in 48 MiB windows ----------------------
size=$(stat -c %s "$PAYLOAD")
[[ $((size % 1048576)) -eq 0 ]] || { echo "payload not MiB aligned" >&2; exit 1; }
"$ADB" push "$WIN\\cache-payload17.img" /tmp/payload.img >/dev/null
"$ADB" shell "dd if=/tmp/payload.img of=$P15 bs=1048576 2>/dev/null; sync; rm -f /tmp/payload.img"
sync

for ((off = 0; off < size; off += 48 * 1048576)); do
    want=$(( size - off < 48 * 1048576 ? size - off : 48 * 1048576 ))
    md5=$(dd if="$PAYLOAD" bs=1048576 skip=$((off / 1048576)) count=$((want / 1048576)) status=none | md5sum | h)
    got=$("$ADB" shell "dd if=$P15 bs=1048576 skip=$((off / 1048576)) count=$((want / 1048576)) 2>/dev/null | md5sum" | h)
    if [ "$got" = "$md5" ]; then
        echo "p15 off=$off bytes=$want ${md5:0:12} OK"
    else
        echo "p15 off=$off bytes=$want want=${md5:0:12} got=${got:0:12} MISMATCH" >&2
        exit 1
    fi
done

# ---- p11 boot, 1767 x 4096 = 7,237,632 bytes ------------------------------
bsize=$(stat -c %s "$BOOT")
[[ $((bsize % 4096)) -eq 0 ]] || { echo "boot not 4096 aligned" >&2; exit 1; }
"$ADB" push "$WIN\\boot-ack54-los18-v347.img" /tmp/boot.img >/dev/null
"$ADB" shell "dd if=/tmp/boot.img of=$P11 bs=4096 2>/dev/null; sync; rm -f /tmp/boot.img"
sync
md5=$(md5sum < "$BOOT" | h)
got=$("$ADB" shell "dd if=$P11 bs=4096 count=$((bsize / 4096)) 2>/dev/null | md5sum" | h)
if [ "$got" = "$md5" ]; then
    echo "p11 bytes=$bsize ${md5:0:12} OK"
else
    echo "p11 want=${md5:0:12} got=${got:0:12} MISMATCH" >&2
    exit 1
fi

echo "ready: adb reboot"
