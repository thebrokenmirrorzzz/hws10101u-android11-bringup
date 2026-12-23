#!/system/bin/sh
# hws10101u: print the newest ANR trace header every minute.
# Light on purpose: the old hws-crashdump walked /proc and kill -3'd systemui,
# which itself slowed the device down.  This only reads one file.
exec 1>/dev/kmsg 2>&1
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null

last=""
i=0
while [ $i -lt 240 ]; do
    f=$(ls -t /data/anr/anr_* 2>/dev/null | head -1)
    if [ -n "$f" ] && [ "$f" != "$last" ]; then
        last="$f"
        echo "<hwsanr: file=$f size=$(stat -c %s "$f" 2>/dev/null)>"
        grep -a -m3 -E '^Subject:|^Cmd line:|^----- pid' "$f" 2>/dev/null
        awk '/^"main"/{f=1} f{print; c++} c>25{exit}' "$f" 2>/dev/null
        echo "<hwsanr: end>"
    fi
    i=$((i + 1))
    sleep 60
done
