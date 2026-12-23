#!/usr/bin/env bash
# Wait for the tablet to appear in fastboot, then flash boot (p11) and reboot.
# Only the boot partition is written; nothing else is touched.
set -uo pipefail
cd "$(dirname "$0")/platform-tool" || exit 1
img=./k319/boot-ack54-los18-v346.img
for i in $(seq 1 400); do
    if ./fastboot.exe devices 2>/dev/null | grep -q fastboot; then
        echo "device in fastboot after ${i} polls"
        ./fastboot.exe flash boot "$img" 2>&1 | tail -3
        ./fastboot.exe reboot 2>&1 | tail -1
        echo "flashed and rebooted"
        exit 0
    fi
    sleep 3
done
echo "gave up waiting for fastboot"
exit 1
