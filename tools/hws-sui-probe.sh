#!/system/bin/sh
# hws10101u v322: why does SystemUI die?
#
# v321 learned: the two kernel FAULT sites sit a constant 0x1F2E0A apart in a
# 0x88xxxxxx mapping of every SystemUI process, so they are AOT-compiled Java
# (boot-framework.oat), not a shared library.  No tombstone is produced, which
# means the process is not dying from a native signal - it is dying from an
# uncaught Java exception.  Therefore the crash buffer / dropbox is the only
# place that names the Java frame.
#
# File reads only, plus logcat.real (the cache payload's 766-byte "logcat"
# wrapper ignores its arguments and is removed by hws-install-gpu-fix.sh).
exec 1>/dev/kmsg 2>&1
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null

echo "<suip2: probe start>"
lastp=
lastt=
lastd=
i=0
while [ $i -lt 720 ]; do
    p=$(pidof com.android.systemui 2>/dev/null)
    if [ -n "$p" ] && [ "$p" != "$lastp" ]; then
        lastp="$p"
        echo "<suip2: systemui pid=$p>"
        timeout 4 cat /proc/$p/maps 2>/dev/null \
            | grep -a ' r-xp ' \
            | while IFS= read -r l; do echo "sui2-x: $l"; done
        echo "<suip2: maps end>"
    fi
    t=$(ls -t /data/tombstones/tombstone_* 2>/dev/null | head -n 1)
    if [ -n "$t" ]; then
        s=$(stat -c '%Y-%s' "$t" 2>/dev/null)
        if [ -n "$s" ] && [ "$s" != "$lastt" ]; then
            lastt="$s"
            echo "<suip2: tomb=$t sig=$s>"
            head -n 110 "$t" 2>/dev/null | while IFS= read -r l; do echo "$l"; done
            echo "<suip2: tomb end>"
        fi
    fi
    d=$(ls -t /data/system/dropbox 2>/dev/null | head -n 1)
    if [ -n "$d" ]; then
        ds=$(stat -c '%Y-%s' "/data/system/dropbox/$d" 2>/dev/null)
        key="$d/$ds"
        if [ -n "$ds" ] && [ "$key" != "$lastd" ]; then
            lastd="$key"
            echo "<suip2: drop=$d sig=$ds>"
            tmp=/data/local/tmp/suidrop.txt
            : > "$tmp"
            for c in "/system/bin/toybox gzip -dc" "/system/bin/toybox zcat" \
                     "gzip -dc" "zcat"; do
                $c "/data/system/dropbox/$d" > "$tmp" 2>/dev/null
                [ -s "$tmp" ] && break
            done
            if [ -s "$tmp" ]; then
                head -n 70 "$tmp" 2>/dev/null | while IFS= read -r l; do echo "drop: $l"; done
            else
                echo "drop: (could not decompress)"
            fi
            rm -f "$tmp"
            echo "<suip2: drop end>"
        fi
    fi
    if [ $((i % 3)) -eq 0 ]; then
        c=$(timeout 5 /system/bin/logcat.real -b crash -d -t 60 -v brief 2>/dev/null)
        if [ -n "$c" ]; then
            echo "$c" | while IFS= read -r l; do echo "crashbuf: $l"; done
        fi
    fi
    i=$((i + 1))
    sleep 5
done
echo "<suip2: probe stop>"
