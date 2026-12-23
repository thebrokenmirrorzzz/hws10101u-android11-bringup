#!/system/bin/sh
# hws10101u v298: compressed swap for a 768 MB Android 11 device.
#
# The board has 1 GB of DRAM but the stock bootloader hands the kernel
# mem=768M, and CONFIG_ZSMALLOC was off, so the system had no swap at all.
# With no swap the only way to reclaim anonymous pages is to kill a process,
# which is what "SystemUI isn't responding" plus the crash dialogs amount to.
# zram gives the kernel somewhere to page out to, at ~2-3x compression.
#
# 320 MB of zram on 768 MB RAM is the usual ~40% sizing; lz4 is the cheapest
# compressor for this 4-core A9.
exec 1>/dev/kmsg 2>&1
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null

if grep -q zram /proc/swaps 2>/dev/null; then
    echo "<hwszram: already active>"
    grep zram /proc/swaps
    exit 0
fi

# ueventd may not have created the node (no rule for the zram subsystem).
dev=/dev/block/zram0
if [ ! -e "$dev" ]; then
    d=$(cat /sys/class/block/zram0/dev 2>/dev/null)
    if [ -n "$d" ]; then
        mkdir -p /dev/block
        mknod "$dev" b "${d%%:*}" "${d#*:}"
    fi
fi
if [ ! -e "$dev" ]; then
    echo "<hwszram: no zram device (CONFIG_ZRAM not built in?)>"
    exit 1
fi

echo lz4 > /sys/block/zram0/comp_algorithm 2>/dev/null
echo 335544320 > /sys/block/zram0/disksize

if ! mkswap "$dev"; then
    echo "<hwszram: mkswap failed>"
    exit 1
fi
if ! swapon "$dev"; then
    echo "<hwszram: swapon failed>"
    exit 1
fi

echo "<hwszram: disksize=$(cat /sys/block/zram0/disksize) comp=$(cat /sys/block/zram0/comp_algorithm 2>/dev/null)>"
grep -E 'zram|Filename' /proc/swaps
