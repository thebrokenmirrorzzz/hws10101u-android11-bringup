#!/system/bin/sh
# hws10101u v297: why do apps die?
#
# v296 showed no new /data/anr files while the screen kept popping "no
# response" dialogs, so the frames are either Java crashes (FATAL EXCEPTION,
# which only lands in the crash log buffer) or native crashes (tombstones).
# This probe prints both, plus the memory picture that decides whether the
# system is thrashing (768 MB, no swap, isLowRamDevice=false).
#
# Deliberately passive: no kill -3, no /proc walking beyond one ps line.
exec 1>/dev/kmsg 2>&1
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null

echo "<hwscrash: probe start>"
# one-shot: what the framework believes about this device.  ro.build.date tells
# whether the freshly flashed system image is live; the compiler filter comes
# from the low-RAM product config.
echo "<hwscrash: low_ram=$(getprop ro.config.low_ram) heap=$(getprop dalvik.vm.heapsize) grow=$(getprop dalvik.vm.heapgrowthlimit) zram=$(getprop ro.config.zram)>"
echo "<hwscrash: build_date=$(getprop ro.build.date) sscf=$(getprop dalvik.vm.systemservercompilerfilter) fingerprint=$(getprop ro.build.fingerprint)>"
# hws10101u: whether the HALs actually registered.  Our audio HAL publishes on
# /dev/vndbinder while audioserver looks the factory up through
# hwservicemanager, so both lists matter: hwbinder entries come from init's
# "interface" declarations, vndbinder entries from the HAL itself.
echo "<hwssvc-hw: $(service list 2>/dev/null | grep -iE 'audio|light|keymaster' | tr '\n' ' ')>"
echo "<hwssvc-vnd: $(vndservice list 2>/dev/null | grep -iE 'audio|light|keymaster' | tr '\n' ' ')>"
# hws10101u: run the audio HAL binary by hand.  The service is up but nothing
# registers, so its own stderr is the only place the real reason (dlopen
# failure, addService failure) shows up.
echo "<hwsaudio: $(ls -l /vendor/bin/hw/android.hardware.audio.service /vendor/lib/hw/android.hardware.audio@2.0-impl.so /vendor/lib/hw/audio.primary.default.so /dev/vndbinder /dev/hwbinder /dev/binderfs/binder /dev/binderfs/hwbinder /dev/binderfs/vndbinder 2>&1 | tr '\n' '|')>"
echo "<hwsaudio-run: $(timeout 5 /vendor/bin/hw/android.hardware.audio.service 2>&1 | head -n 6 | tr '\n' '|')>"

prev=""
eprev=""
dprev=""
aprev=""
tprev=""
i=0
while [ $i -lt 240 ]; do
    # ---- DropBoxManager: the authoritative crash / ANR / wtf records ----
    # logcat -b events comes back empty on this image (no boot_progress, no
    # am_kill), but every one of those events is also written as a text file
    # under /data/system/dropbox.  The file name carries the tag, so even just
    # the listing says why the framework restarted.
    # NOTE: this busybox rejects "head -3"; only "head -n 3" exists.
    d=$(ls -t /data/system/dropbox 2>/dev/null | head -n 3)
    if [ -n "$d" ] && [ "$d" != "$dprev" ]; then
        dprev="$d"
        echo "<hwsdb: $(echo "$d" | tr '\n' ' ')>"
        for f in $d; do
            echo "<hwsdb: --- $f>"
            # dropbox stores text reports gzipped and this image has no working
            # gzip on PATH, so try every decompressor that might exist and say
            # so when none of them worked.
            if [ "${f%.gz}" != "$f" ]; then
                tmp=/data/local/tmp/hwsdb.txt
                : > "$tmp"
                for dcmd in "/system/bin/toybox gzip -dc" "gzip -dc" \
                            "busybox gzip -dc" "/system/bin/toybox zcat" "zcat" \
                            "gunzip -c"; do
                    $dcmd "/data/system/dropbox/$f" > "$tmp" 2>/dev/null
                    [ -s "$tmp" ] && { echo "<hwsdb: via $dcmd>"; break; }
                done
                if [ -s "$tmp" ]; then
                    # The report defeats sed/awk/cut here (very long records,
                    # and a kmsg write over ~1 KB is rejected by the kernel).
                    # base64 wraps at 76 columns, so every line is safe to
                    # write; decode it on the host side.
                    echo "<hwsdb: size=$(stat -c %s "$tmp") base64 below>"
                    head -c 2500 "$tmp" | base64
                    echo "<hwsdb: base64 end>"
                else
                    echo "<hwsdb: no decompressor worked for $f>"
                fi
                rm -f "$tmp"
            else
                sed -n '1,60p' "/data/system/dropbox/$f" 2>/dev/null | cut -c1-190
            fi
        done
        echo "<hwsdb: end>"
    fi

    # ---- /data/anr: watchdog and ANR traces land here as plain text ----
    a=$(ls -t /data/anr 2>/dev/null | head -n 2)
    if [ -n "$a" ] && [ "$a" != "$aprev" ]; then
        aprev="$a"
        echo "<hwsanr2: $(echo "$a" | tr '\n' ' ')>"
        for f in $a; do
            echo "<hwsanr2: --- $f>"
            sed -n '1,12p' "/data/anr/$f" 2>/dev/null | cut -c1-190
            echo "<hwsanr2: main-thread block>"
            # The watchdog says "Blocked in handler on main thread"; the
            # answer is the main thread's stack, which is one paragraph in
            # this file.  Clip every line so a kmsg write stays under 1 KB.
            sed -n '/^"main"/,/^$/p' "/data/anr/$f" 2>/dev/null \
                | cut -c1-190 | head -n 45
        done
        echo "<hwsanr2: end>"
    fi

    # ---- event log: keep trying, print whatever it yields verbatim ----
    e=$(logcat -b events -d -v brief 2>&1 | tail -n 40)
    if [ -n "$e" ] && [ "$e" != "$eprev" ]; then
        eprev="$e"
        echo "<hwsevt>"
        echo "$e"
        echo "<hwsevt: end>"
    fi

    # ---- one-shot: where is system_server stuck? ----
    # The watchdog subject is "Blocked in handler on main thread", and this
    # kernel has no CONFIG_STACKTRACE, so /proc/<pid>/stack does not exist.
    # sysrq-t dumps every task's kernel stack instead: that says whether the
    # main thread waits on a futex (a lock) or on I/O, and the other threads
    # in the same dump show who holds it.  One shot only - it is verbose.
    up=$(cut -d. -f1 /proc/uptime 2>/dev/null)
    if [ -z "$dumped" ] && [ -w /proc/sysrq-trigger ] && [ -n "$up" ] && [ "$up" -gt 150 ]; then
        dumped=1
        p=$(pidof system_server 2>/dev/null)
        set -- $p
        p=${1:-0}
        echo "<hwsss: at=${up}s pid=$p state=$(cut -d' ' -f3 /proc/$p/stat 2>/dev/null) wchan=$(cat /proc/$p/wchan 2>/dev/null)>"
        echo "<hwssysrq: dumping all task stacks>"
        echo t > /proc/sysrq-trigger 2>/dev/null
        echo "<hwssysrq: end>"
    fi

    # ---- one-shot: navigation-bar ground truth (v347) ----
    # v326 enabled config_showNavigationBar via the device overlay and v346 runs
    # stable on it, but the only boot-log evidence is UserManagerService saying
    # the com.android.internal.systemui.navbar.* RRO packages are "whitelisted
    # but not present".  That makes it impossible to tell from the serial log
    # whether the three-button bar and the Settings gesture page actually work.
    # Wait until SystemUI is up, then print what the framework believes: the
    # secure setting, whether the RRO packages were parsed at all, the overlay
    # state, and the on-screen NavigationBar window list.
    if [ -z "$navdumped" ] && [ -n "$up" ] && [ "$up" -gt 260 ]; then
        navdumped=1
        echo "<hwsnav: up=${up}s mode=$(settings get secure navigation_mode 2>&1)>"
        echo "<hwsnav: pkgs=$(pm list packages 2>/dev/null | grep -c 'systemui\.navbar')>"
        echo "<hwsnav: names=$(pm list packages 2>/dev/null | grep 'systemui\.navbar' | tr '\n' ' ')>"
        echo "<hwsnav: apks=$(ls /system/product/overlay 2>/dev/null | grep -c '^NavigationBarMode')>"
        echo "<hwsnav: overlays=$(cmd overlay list 2>/dev/null | grep -i 'navbar' | tr -s ' ' | tr '\n' '|')>"
        echo "<hwsnav: win=$(dumpsys window windows 2>/dev/null | grep -iE 'NavigationBar' | head -n 4 | cut -c1-150 | tr '\n' '|')>"
        echo "<hwsnav: end>"
    fi

    # ---- one-shot: what is actually on the display (v351) ----
    # After bootanimation the panel went black while SF kept rendering.  The
    # boot log stops at the hws-diag window (~116 s), so nothing after that was
    # visible.  Print the resumed activity, the window list, the SurfaceFlinger
    # layer list and the process table once the launcher should be up.
    if [ -z "$dispdumped" ] && [ -n "$up" ] && [ "$up" -gt 300 ]; then
        dispdumped=1
        echo "<hwsdisp: resumed=$(dumpsys activity activities 2>/dev/null | grep -m1 -E 'mResumedActivity|topResumedActivity' | tr -s ' ' | cut -c1-140)>"
        echo "<hwsdisp: wins=$(dumpsys window windows 2>/dev/null | grep -c 'Window #')>"
        echo "<hwsdisp: winnames=$(dumpsys window windows 2>/dev/null | grep 'Window #' | head -n 10 | sed 's/.*u0 //' | cut -c1-38 | tr '\n' '|')>"
        echo "<hwsdisp: sflayers=$(dumpsys SurfaceFlinger --list 2>/dev/null | head -n 14 | cut -c1-40 | tr '\n' '|')>"
        echo "<hwsdisp: procs=$(ps -A -o PID,NAME 2>/dev/null | grep -E 'launcher|trebuchet|systemui|surfaceflinger' | tr '\n' ' ')>"
        echo "<hwsdisp: input=$(grep -E 'N: Name|H: Handlers' /proc/bus/input/devices 2>/dev/null | tr '\n' ' ' | cut -c1-280)>"
        echo "<hwsdisp: end>"
    fi

    # ---- one-shot: why does system_server's main thread never finish? (v368)
    #
    # v367: the last SystemServerTiming phase is SetWindowManagerService at
    # t=118.6 s, and the Watchdog's own stack dump shows the main thread inside
    #   SystemServiceManager.startService(SystemServiceManager.java:150)
    #   <- SystemServer.startOtherServices(SystemServer.java:1587)
    # i.e. Constructor.newInstance() of NotificationManagerService.  At t=176 s
    # the main thread is "R running" with tens of seconds of CPU on the binder
    # threads, so it is spinning, not waiting on a lock, and the restarted
    # zygote logs "Verification of ..." for framework.jar classes: everything
    # points at ART doing class verification at runtime because the prebuilt
    # oat/vdex is missing or rejected.  Confirm it here instead of guessing.
    if [ -z "$artdumped" ] && [ -n "$up" ] && [ "$up" -gt 200 ]; then
        artdumped=1
        ss=$(pidof system_server 2>/dev/null)
        echo "<hwsart: up=${up}s system_server=$ss>"
        echo "<hwsart: oat-dir=$(ls /system/framework/oat/arm 2>&1 | head -n 14 | tr '\n' ' ')>"
        echo "<hwsart: oat-files=$(ls -l /system/framework/oat/arm/framework.odex /system/framework/oat/arm/framework.vdex /system/framework/oat/arm/services.odex /system/framework/oat/arm/services.vdex 2>&1 | tr '\n' '|')>"
        echo "<hwsart: jars=$(ls -l /system/framework/framework.jar /system/framework/services.jar 2>&1 | tr '\n' '|')>"
        echo "<hwsart: dalvik-cache=$(ls -l /data/dalvik-cache 2>&1 | head -n 6 | tr '\n' '|')>"
        echo "<hwsart: props=$(getprop 2>/dev/null | grep -iE 'dalvik|dex2oat|pm\.dexopt|art\.' | tr '\n' ' ' | cut -c1-420)>"
        # v369: framework.odex is genuinely absent, but the boot image itself
        # lives in the ART apex (javalib/arm/boot.art in R), so the question is
        # whether that one is present and whether ART accepted it.  ART falls
        # back to runtime verification when the boot image is missing *or* when
        # the bootclasspath jars no longer match it.
        echo "<hwsart: apex=$(ls /apex 2>&1 | tr '\n' ' ')>"
        echo "<hwsart: art-javalib=$(ls -l /apex/com.android.art/javalib/ 2>&1 | head -n 12 | tr '\n' '|')>"
        echo "<hwsart: art-boot=$(ls -l /apex/com.android.art/javalib/arm/boot.art /apex/com.android.art/javalib/arm/boot.oat /apex/com.android.art/javalib/arm/boot.vdex 2>&1 | tr '\n' '|')>"
        echo "<hwsart: sys-boot=$(ls -l /system/framework/boot.art /system/framework/boot.oat /system/framework/boot.vdex 2>&1 | tr '\n' '|')>"
        echo "<hwsart: apex-mount=$(grep -i apex /proc/mounts 2>/dev/null | head -n 4 | tr '\n' '|')>"
        echo "<hwsart: art-log=$(/system/bin/logcat.real -b main -d -v brief 2>/dev/null | grep -iE 'boot image|boot\.art|boot\.oat|fallback|Unable to open|No such file' | head -n 12 | tr '\n' '|' | cut -c1-600)>"
        # v372: pidof can return more than one pid (v371 saw "568 1078"), and
        # "/proc/568 1078/task/*" does not glob, so the v371 dump printed
        # nothing at all.  Iterate per pid and add the current syscall, which
        # is what identifies a thread stuck in a native call.
        for p in $ss; do
            for t in /proc/$p/task/*; do
                tid=${t##*/}
                echo "<hwsart: pid=$p tid=$tid $(cat $t/comm 2>/dev/null) st=$(sed -n 's/.*) \([A-Z]\) .*/\1/p' $t/stat 2>/dev/null) cpu=$(awk '{print $14+$15}' $t/stat 2>/dev/null) w=$(cat $t/wchan 2>/dev/null) sc=$(head -n 1 $t/syscall 2>/dev/null | cut -c1-48)>"
            done
        done
        echo "<hwsart: end>"
    fi

    # ---- one-shot: native backtrace, because ART cannot dump (v372) ----
    #
    # v371 sent SIGQUIT at t=195 s and got nothing: no /data/anr/traces.txt, no
    # "reacting to signal", no "Wrote stack traces to tombstoned".  ART's
    # SignalCatcher has to suspend every thread to dump, and the Watchdog never
    # printed GOODBYE either - it needs the same suspension - so some thread is
    # sitting in a native call that never returns.  debuggerd -b stops the
    # threads with ptrace instead, so it works where ART cannot, and its
    # backtrace names the syscall that thread is parked in.
    if [ -z "$dbgdumped" ] && [ -n "$up" ] && [ "$up" -gt 150 ]; then
        dbgdumped=1
        for p in $(pidof system_server 2>/dev/null); do
            echo "<hwsdbg: up=${up}s pid=$p>"
            tmp=/data/local/tmp/hwsdbg.txt
            timeout 25 debuggerd -b "$p" > "$tmp" 2>&1
            echo "<hwsdbg: bytes=$(stat -c %s "$tmp" 2>/dev/null) threads=$(grep -c '^pid: ' "$tmp" 2>/dev/null)>"
            echo "<hwsdbg: headers=$(grep '^pid: ' "$tmp" 2>/dev/null | head -n 40 | tr '\n' '|' | cut -c1-1200)>"
            awk -v p="$p" '
                $0 ~ ("tid: " p ",") { on=1 }
                on && /^pid: / && $0 !~ ("tid: " p ",") { exit }
                on { print }
            ' "$tmp" 2>/dev/null | head -n 45 > /data/local/tmp/hwsdbg-main.txt
            echo "<hwsdbg: main bytes=$(stat -c %s /data/local/tmp/hwsdbg-main.txt 2>/dev/null) base64 below>"
            base64 /data/local/tmp/hwsdbg-main.txt 2>/dev/null | head -c 2500
            echo "<hwsdbg: base64 end>"
            rm -f "$tmp" /data/local/tmp/hwsdbg-main.txt
        done
        echo "<hwsdbg: end>"
    fi

    # ---- one-shot: main-thread stack while system_server is stalled (v371) ----
    #
    # v370 removed the ART verification cost (dalvik.vm.extra-opts=-Xverify:none,
    # zero "Verification of" lines) but the main thread still stops making
    # progress: the last SystemServerTiming phase is StartWifi at t=122.6 s and
    # nothing follows it, while bootanimation and HWC keep running.  v369's
    # dump was scheduled at up>280 s and by then system_server was already gone
    # ("<hwsart2: system_server=>"), so take it at up>140 s - inside the stall -
    # and keep a second attempt at up>230 s.
    if [ -z "$artdumped2" ] && [ -n "$up" ] && [ "$up" -gt 140 ]; then
        artdumped2=1
        ss=$(pidof system_server 2>/dev/null)
        echo "<hwsart2: up=${up}s system_server=$ss>"
        echo "<hwsart2: wifi-svc=$(service list 2>/dev/null | grep -i wifi | tr '\n' '|' | cut -c1-300)>"
        echo "<hwsart2: wifi-hal=$(ls /vendor/bin/hw/*wifi* /system/bin/hw/*wifi* 2>&1 | tr '\n' '|' | cut -c1-300)>"
        echo "<hwsart2: wifi-props=$(getprop 2>/dev/null | grep -iE 'wifi|wlan' | tr '\n' ' ' | cut -c1-400)>"
        echo "<hwsart2: wificond=$(pidof wificond 2>/dev/null)>"
        if [ -n "$ss" ]; then
            rm -f /data/anr/traces.txt 2>/dev/null
            kill -3 "$ss" 2>/dev/null
            sleep 12
            tmp=/data/local/tmp/hwsart2.txt
            sed -n '/"main" prio/,/^$/p' /data/anr/traces.txt 2>/dev/null \
                | head -n 70 > "$tmp"
            echo "<hwsart2: main-stack bytes=$(stat -c %s "$tmp" 2>/dev/null) base64 below>"
            base64 "$tmp" 2>/dev/null | head -c 2500
            echo "<hwsart2: base64 end>"
            if [ ! -s "$tmp" ]; then
                echo "<hwsart2: traces head=$(head -n 25 /data/anr/traces.txt 2>&1 | tr '\n' '|' | cut -c1-700)>"
            fi
            rm -f "$tmp"
        fi
        echo "<hwsart2: end>"
    fi

    # ---- second attempt: same dump later in the stall (v371) ----
    if [ -z "$artdumped3" ] && [ -n "$up" ] && [ "$up" -gt 230 ]; then
        artdumped3=1
        ss=$(pidof system_server 2>/dev/null)
        echo "<hwsart3: up=${up}s system_server=$ss>"
        if [ -n "$ss" ]; then
            rm -f /data/anr/traces.txt 2>/dev/null
            kill -3 "$ss" 2>/dev/null
            sleep 12
            tmp=/data/local/tmp/hwsart3.txt
            sed -n '/"main" prio/,/^$/p' /data/anr/traces.txt 2>/dev/null \
                | head -n 70 > "$tmp"
            echo "<hwsart3: main-stack bytes=$(stat -c %s "$tmp" 2>/dev/null) base64 below>"
            base64 "$tmp" 2>/dev/null | head -c 2500
            echo "<hwsart3: base64 end>"
            rm -f "$tmp"
        fi
        echo "<hwsart3: end>"
    fi

    # ---- periodic: post-boot framework state (v351) ----
    # The only main/system logcat in the serial stream comes from hws-diag's
    # three samples at boot.  Dump the interesting tags ourselves so SF and
    # ActivityManager errors after t=116 s are not invisible.
    if [ -n "$up" ] && [ "$up" -gt 120 ] && [ $((i % 4)) -eq 0 ]; then
        u=$(/system/bin/logcat.real -d -b main -b system -t 40 -v brief 2>/dev/null \
            | tail -n 20 | cut -c1-140)
        f=$(/system/bin/logcat.real -d -b main -b system -t 800 -v brief 2>/dev/null \
            | grep -i -E 'RenderEngine|ImageManager|EGL|GLConsumer|FATAL|Failed to bind|glCheckFramebuffer|not complete|create image|Verification of|Watchdog|system_server' \
            | tail -n 20 | cut -c1-140)
        if [ -n "$u$f" ] && [ "$u$f" != "$lprev" ]; then
            lprev="$u$f"
            # Write straight to the serial gadget: kmsg drops these lines
            # (the block markers survived, the logcat text did not).
            {
                echo "<hwslog>"
                echo "$u" | tr -d '\r'
                if [ -n "$f" ]; then
                    echo "<hwslog-filter>"
                    echo "$f" | tr -d '\r'
                fi
                echo "<hwslog: end>"
            } > /dev/ttyGS0 2>/dev/null
        fi
        # Display/power state: distinguishes "screen off" from "black frame".
        pw=$(dumpsys power 2>/dev/null | grep -m2 -E 'mWakefulness=|Display Power' \
             | tr -s ' ' | tr '\n' ' ' | cut -c1-130)
        ds=$(dumpsys display 2>/dev/null | grep -m2 -E 'mScreenState|mGlobalDisplayState' \
             | tr -s ' ' | tr '\n' ' ' | cut -c1-90)
        if [ -n "$pw$ds" ] && [ "$pw$ds" != "$pwprev" ]; then
            pwprev="$pw$ds"
            echo "<hwspwr: $pw | $ds>"
        fi
    fi

    # ---- Java crash log buffer (FATAL EXCEPTION / native crash blocks) ----
    c=$(logcat -b crash -d -v brief 2>/dev/null | tail -n 120)
    if [ -n "$c" ] && [ "$c" != "$prev" ]; then
        prev="$c"
        echo "<hwscrash: crash-buffer>"
        echo "$c"
        echo "<hwscrash: end>"
    fi

    # ---- newest tombstone (native crash) ----
    t=$(ls -t /data/tombstones/tombstone_* 2>/dev/null | head -1)
    if [ -n "$t" ] && [ "$t" != "$tprev" ]; then
        tprev="$t"
        echo "<hwscrash: tombstone=$t size=$(stat -c %s "$t" 2>/dev/null)>"
        # Abort message + the crashing thread's backtrace are near the top; the
        # whole file is plain text with short lines.
        head -n 45 "$t" 2>/dev/null | cut -c1-190
        echo "<hwscrash: end>"
    fi

    # ---- memory: is the system thrashing? ----
    if [ $((i % 4)) -eq 0 ]; then
        m=$(grep -aE '^(MemFree|MemAvailable|CmaTotal|CmaFree|SwapTotal|SwapFree|Buffers|Cached):' /proc/meminfo | tr '\n' ' ')
        p=$(grep -aE '^(some|full)' /proc/pressure/memory 2>/dev/null | tr '\n' ' ')
        echo "<hwsmm: $m | PSI: $p>"
    fi

    i=$((i + 1))
    sleep 15
done
echo "<hwscrash: probe stop>"
