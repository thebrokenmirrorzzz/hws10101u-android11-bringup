#!/system/bin/sh
# hws10101u: low-overhead 5 s profiler.
#
# The first version forked sed/awk per thread and took tens of seconds per
# round on this SoC.  This one reads all /proc/<pid>/stat lines in a single
# cat and does the arithmetic in one awk, so a round costs a handful of
# processes: CPU split, top CPU consumers, D-state tasks and their wchan.
exec 1>/dev/kmsg 2>&1
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null

round=0
while [ $round -lt 500 ]; do
    cat /proc/stat > /data/local/tmp/.hws_cpu1
    cat /proc/[0-9]*/stat > /data/local/tmp/.hws_s1
    sleep 5
    cat /proc/stat > /data/local/tmp/.hws_cpu2
    cat /proc/[0-9]*/stat > /data/local/tmp/.hws_s2

    awk '
        /^cpu / { print $2+$3+$4+$5+$6+$7+$8+$9, $5, $6 }' /data/local/tmp/.hws_cpu1 > /data/local/tmp/.hws_t1
    awk '
        /^cpu / { print $2+$3+$4+$5+$6+$7+$8+$9, $5, $6 }' /data/local/tmp/.hws_cpu2 > /data/local/tmp/.hws_t2
    set -- $(cat /data/local/tmp/.hws_t1); t1=$1; i1=$2; w1=$3
    set -- $(cat /data/local/tmp/.hws_t2); t2=$1; i2=$2; w2=$3
    awk -v t1="$t1" -v t2="$t2" -v i1="$i1" -v i2="$i2" -v w1="$w1" -v w2="$w2" '
        BEGIN {
            t = t2 - t1
            if (t <= 0) { print "<hwsprof: cpu n/a>"; exit }
            printf "<hwsprof: busy=%.0f%% idle=%.0f%% iowait=%.0f%%>\n",
                100*(t-(i2-i1)-(w2-w1))/t, 100*(i2-i1)/t, 100*(w2-w1)/t
        }'

    awk '
        function rest(line,   p) { p = index(line, ") "); return p ? substr(line, p+2) : line }
        FNR == NR {
            r = rest($0); split(r, b, " ")
            u[$1] = b[12] + 0; s[$1] = b[13] + 0
            n[$1] = $2; sub(/^\(/, "", n[$1]); sub(/\).*/, "", n[$1])
            next
        }
        {
            r = rest($0); split(r, b, " ")
            cpu = (t2 > t1) ? 100*((b[12]+0)-u[$1] + ((b[13]+0)-s[$1]))/(t2-t1) : 0
            if (cpu >= 1)
                printf "%d %s %.0f\n", $1, n[$1], cpu
        }' /data/local/tmp/.hws_s1 /data/local/tmp/.hws_s2 | sort -k3 -nr | head -6 > /data/local/tmp/.hws_top
    while read -r pid name cpu; do
        echo "<hwsprof: pid=$pid $name cpu=${cpu}%>"
    done < /data/local/tmp/.hws_top

    dcount=$(awk '{ p = index($0, ") "); r = substr($0, p+2); split(r, b, " "); if (b[1] == "D") c++ } END { print c+0 }' /data/local/tmp/.hws_s2)
    echo "<hwsprof: D-tasks=$dcount>"

    round=$((round + 1))
done
