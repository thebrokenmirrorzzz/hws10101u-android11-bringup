#!/usr/bin/env bash
# One Recovery session:
#   1) write the raw system image (v323: BatteryMeterView fix only) to p16,
#   2) write the boot image (v325: app_widgets payload, no nav bar) to p11,
#   3) reboot.
# Both writes are verified by reading the device back and comparing md5.
set -uo pipefail

SYS=${1:?usage: flash-v323-system-v325-boot.sh <system-raw.img> <boot.img>}
BOOT=${2:?usage: flash-v323-system-v325-boot.sh <system-raw.img> <boot.img>}
ADB=/mnt/d/platform-tool/adb.exe
DIR=/mnt/c/Users/guduy/AppData/Local/Temp/hws-sysflash
WIN='C:\Users\guduy\AppData\Local\Temp\hws-sysflash'
SYSDEV=/dev/block/mmcblk0p16
BOOTDEV=/dev/block/mmcblk0p11
BLK=4096
CHUNK=$((100 * 1024 * 1024))
h() { grep -oE '[0-9a-f]{32}' | head -n 1; }

mkdir -p "$DIR"

echo "=== system: $SYS -> $SYSDEV ==="
bash "/mnt/c/Users/guduy/Documents/MyProject/MediaPad 10 FHD s10-101u/flash-p16-resume.sh" "$SYS" 0 || { echo "system flash failed"; exit 1; }

echo "=== boot: $BOOT -> $BOOTDEV ==="
size=$(stat -c %s "$BOOT")
pad=$(( (BLK - size % BLK) % BLK ))
total=$((size + pad))
cp -f "$BOOT" "$DIR/boot.bin"
if [ "$pad" -ne 0 ]; then dd if=/dev/zero bs=1 count=$pad status=none >> "$DIR/boot.bin"; fi
md5=$(md5sum < "$DIR/boot.bin" | h)
ok=0
for try in 1 2 3 4; do
    if "$ADB" push "$WIN"'\boot.bin' /tmp/boot.bin >/dev/null 2>&1; then
        if "$ADB" shell "dd if=/tmp/boot.bin of=$BOOTDEV bs=$BLK conv=notrunc 2>/dev/null; sync; rm -f /tmp/boot.bin" >/dev/null 2>&1; then
            ok=1; break
        fi
    fi
    echo "boot push/dd retry $try"; sleep 3
done
[ "$ok" -eq 1 ] || { echo "boot write failed"; exit 1; }
got=$("$ADB" shell "dd if=$BOOTDEV bs=$BLK count=$((total / BLK)) 2>/dev/null | md5sum" | h)
rm -f "$DIR/boot.bin"
if [ "$got" = "$md5" ]; then
    echo "boot p11 verified ${md5:0:12} bytes=$size"
else
    echo "boot p11 MISMATCH want=${md5:0:12} got=${got:0:12}"; exit 1
fi

"$ADB" reboot
echo "flashed system v323 + boot v325, rebooting"
