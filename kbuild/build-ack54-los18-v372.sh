#!/usr/bin/env bash
# Build an isolated ACK android11-5.4 kernel for the Android 11 p16-only probe.
# Baseline switch: k319 (kernel.org 4.19.0) -> kack54 (aosp-mirror
# kernel_common android11-5.4-lts, 5.4.301).  Board code ported per
# /tmp/ourpatches plus clk-hi3620.c / hi3620-clock.h additions.
set -euo pipefail

kbuild=/home/thebrokenmirror/kbuild
kernel=$kbuild/kack54
old=$kbuild/early-boot-v30.B99txQyC/out
prev=$kbuild/k319-out-los18-firststage-v66
out=$kbuild/kack54-out-v73
cross=$HOME/lineage18.1/prebuilts/gcc/linux-x86/arm/arm-linux-androideabi-4.9/bin/arm-linux-androideabi-
# The 4.9 prebuilt defaults to GNU gold; 5.4's Kconfig refuses gold for the
# kernel proper, so point LD at the bundled BFD linker explicitly.
ld=${cross}ld.bfd
win='/mnt/c/Users/guduy/Documents/MyProject/MediaPad 10 FHD s10-101u/platform-tool'
# hws10101u v150: v149 was built without HWS10101U_DIAG_INIT and therefore
# fell back to $prev/init_first_stage (the old k319 diagnostic build). That init
# aborts in ReadFirstStageFstab() with "expected only the read-only p16 system
# fstab" once /system is switched, and PID 1 parks for ever. The good build (the
# one v148 booted with) is the m Make output at $gfx/ramdisk/init, so use it as
# the default and fail loudly if it is ever a build without the v148 early-boot
# "proceed" patch.
init=${HWS10101U_DIAG_INIT:-$HOME/lineage18.1/out/target/product/hws10101u/ramdisk/init}
if [ ! -f "$init" ]; then
    echo "diagnostic init not found at $init" >&2
    exit 1
fi
if ! grep -aq "paired marker missing" "$init"; then
    echo "init at $init lacks the v148 early-boot proceed patch" >&2
    exit 1
fi
v17=$win/k319/boot-419-serial-v17.img
v21=$win/los18.1-early-boot/boot-hws10101u-los18.1-early-v21.img
image=$win/k319/boot-ack54-los18-v372.img
export LD_LIBRARY_PATH=$kbuild/hostlibs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}

[[ ! -e $image ]] || { printf 'Refusing to replace %s\n' "$image" >&2; exit 1; }
mkdir -p "$out"

# hws10101u v125: the ramdisk payload no longer ships the graphins mapper
# *service*. Once the payload channel started working (v123/v124) that rc file
# registered a binderized IMapper on /dev/vndbinder, and libui aborts every
# GraphicBuffer creation with "gralloc-mapper must be in passthrough mode"
# (surfaceflinger died in a loop, screen stayed black). The cache payload keeps
# only the mapper@2.0-impl passthrough library, which is the supported setup.
gfx=$HOME/lineage18.1/out/target/product/hws10101u
payload=$out/payload
rm -rf "$payload"
mkdir -p "$payload/system/vendor/lib/hw" "$payload/system/vendor/etc/init"

# hws10101u v364: the client-target deadlock.  This HWC hands out release
# fences from a sw_sync timeline that only advances when another set() arrives
# (and it keeps the last TWO fences pending).  SurfaceFlinger's client target
# is double-buffered, so after two client-composited frames both buffers have
# pending fences, dequeueBuffer() blocks and composition deadlocks - the black
# screen that appeared as soon as the navigation bar forced client composition
# (translucent top layer, no overlay).  Give SF a third client-target buffer so
# one is always free; the proper fix is to signal release fences on the real
# EDC latch instead of counting frames.
printf 'ro.surface_flinger.max_frame_buffer_acquired_buffers=3
dalvik.vm.extra-opts=-Xverify:none
' > "$payload/build.prop.extra"

# hws10101u v350: v349 also set ro.sf.disable_triple_buffer=1 to cut buffer
# demand.  That deadlocked the display ~40 s after boot: the last EDC flip was
# at t=299.6 s and surfaceflinger then stopped submitting entirely (no crash,
# no restart, GPU submits stopped too).  This HWC still releases buffers two
# frames late, and with only two buffers per surface SF waits for a release
# fence that the next set() would advance - so no next set ever comes.  Keep
# the 128 MiB CMA and the fbheap counters, drop the triple-buffer change.

# hws10101u v124: no fstab lives in the device tree, so init's mount_all never
# returns FS_MGR_MNTALL_DEV_NOT_ENCRYPTED and the "nonencrypted" trigger is
# never queued. class main then never starts: installd is missing and
# system_server dies on its very first IInstalld.dexopt() call. Redo the two
# class_start commands from "on nonencrypted", but from "on boot": that action
# runs after init.rc's own boot block has done class_start hal/core, i.e. after
# servicemanager exists. v123 did it at zygote-start, i.e. BEFORE class core,
# and every class main service failed to register and aborted (SIGABRT storm:
# media.swcodec, media.omx, mediaextractor, keystore, surfaceflinger...).
mkdir -p "$payload/system/etc/init"
cat > "$payload/system/etc/init/hws10101u-framework.rc" <<'EOF'
on boot
    class_start main
    class_start late_start
EOF

# hws10101u v147: empty AIDL lights HAL. LightsService blocks in
# ServiceManager.waitForDeclaredService("android.hardware.light.ILights/default")
# because that interface is mandatory for Android 11; the resulting 60s block
# is what the Watchdog kills system_server over (zygote restarts every ~105s).
# The AOSP example service reports zero lights and UNSUPPORTED_OPERATION for
# everything else - i.e. no light support at all, which is what this device
# needs. It must also be declared in the VINTF manifest above, otherwise
# waitForDeclaredService() keeps waiting.
mkdir -p "$payload/system/vendor/bin/hw" "$payload/system/etc/init"
cp "$gfx/system/vendor/bin/hw/android.hardware.lights-service.example" \
   "$payload/system/vendor/bin/hw/"

# hws10101u v149: the stub is an AIDL service linked against the NDK platform
# variant of the generated interface library. That .so is not in the p16
# image, so the linker aborted with
#   CANNOT LINK EXECUTABLE ... "android.hardware.light-V1-ndk_platform.so"
# Ship it into the overlay. /system/lib is what the other vendor binaries
# already resolve against here (no VNDK dirs on this image); /vendor/lib is
# added as a belt-and-braces copy for the vendor namespace.
mkdir -p "$payload/system/lib" "$payload/system/vendor/lib"
cp "$gfx/system/lib/android.hardware.light-V1-ndk_platform.so" \
   "$payload/system/lib/"
cp "$gfx/system/lib/android.hardware.light-V1-ndk_platform.so" \
   "$payload/system/vendor/lib/"
cat > "$payload/system/etc/init/hws-lights.rc" <<'EOF'
# hws10101u: stdio_to_kmsg so the CHECK/joinThreadPool failure of the stub is
# visible on the relay; user system (not nobody) because a vendor AIDL service
# registering with the single-device binder setup here needs the same identity
# the other HALs use.
service hws-lights /vendor/bin/hw/android.hardware.lights-service.example
    interface aidl android.hardware.light.ILights/default
    class hal
    user system
    group system
    stdio_to_kmsg
EOF

# hws10101u v146: second-stage fallback for the real /data. v145 got as far as
# "p22 superblock magic=0xef53 label=''" and then execl() of mke2fs failed with
# 127 (exec never happened) in first stage, where /linkerconfig does not exist
# yet. This service does the same job from the second stage, where the runtime
# environment is complete, and still runs early enough (on post-fs, i.e. before
# post-fs-data creates the /data skeleton) that the rest of the boot lands on
# the real filesystem. If first stage already mounted p22 the script exits
# immediately.
mkdir -p "$payload/system/bin" "$payload/system/etc/init"
cat > "$payload/system/bin/hws-format-data.sh" <<'EOF'
#!/system/bin/sh
dev=/dev/block/mmcblk0p22
if grep -q "^$dev /data " /proc/mounts 2>/dev/null; then
    echo "hws-format-data: real /data already mounted"
    exit 0
fi
if [ ! -e "$dev" ]; then
    echo "hws-format-data: $dev missing"
    exit 1
fi
label=$(tune2fs -l "$dev" 2>/dev/null | sed -n 's/^Filesystem volume name:[[:space:]]*//p')
echo "hws-format-data: label='$label'"
if [ "$label" != "hwsdata" ]; then
    echo "hws-format-data: formatting $dev"
    umount /data 2>/dev/null
    if ! mke2fs -t ext4 -L hwsdata -F "$dev"; then
        echo "hws-format-data: mke2fs failed"
        exit 1
    fi
fi
if mount -t ext4 -o nosuid,nodev,noatime "$dev" /data; then
    echo "hws-format-data: real /data mounted"
else
    echo "hws-format-data: mount failed"
    exit 1
fi
EOF
chmod 0755 "$payload/system/bin/hws-format-data.sh"
cat > "$payload/system/etc/init/hws-format-data.rc" <<'EOF'
service hws-format-data /system/bin/sh /system/bin/hws-format-data.sh
    class core
    user root
    group root
    disabled
    oneshot
    stdio_to_kmsg

# on post-fs runs before post-fs-data in init.rc's late-init sequence, so the
# /data skeleton that post-fs-data creates lands on the real filesystem.
on post-fs
    exec_start hws-format-data
EOF

# hws10101u v142: device VINTF manifest. libaudiohal decides whether a HAL
# exists with hwservicemanager's getTransport(), which consults only the
# framework/device VINTF manifests - the registered-service table is not
# consulted there. With no manifest on the device every audio query is EMPTY,
# DevicesFactoryHalInterface::create() returns null and AudioFlinger crashes on
# the unchecked mDevicesFactoryHal->getHalPids() dereference. Declare the HALs
# this device actually starts; the audio one is what unblocks audioserver.
mkdir -p "$payload/system/vendor/etc/vintf"
cat > "$payload/system/vendor/etc/vintf/manifest.xml" <<'EOF'
<manifest version="1.0" type="device">
    <hal format="hidl">
        <name>android.hardware.audio</name>
        <transport>hwbinder</transport>
        <version>2.0</version>
        <interface>
            <name>IDevicesFactory</name>
            <instance>default</instance>
        </interface>
    </hal>
    <hal format="hidl">
        <name>android.hardware.graphics.composer</name>
        <transport>hwbinder</transport>
        <version>2.1</version>
        <interface>
            <name>IComposer</name>
            <instance>default</instance>
        </interface>
    </hal>
    <hal format="hidl">
        <name>android.hardware.graphics.allocator</name>
        <transport>hwbinder</transport>
        <version>2.0</version>
        <interface>
            <name>IAllocator</name>
            <instance>default</instance>
        </interface>
    </hal>
    <hal format="hidl">
        <!-- hws10101u v151: passthrough, not hwbinder. libui's Gralloc2Mapper
             aborts with "gralloc-mapper must be in passthrough mode" when it
             finds a remote mapper service, and waits for ever when the service
             rc is blanked but the manifest promises hwbinder. With
             transport=passthrough, hwservicemanager tells the client to use
             PassthroughServiceManager, which loads
             android.hardware.graphics.mapper@2.0-impl.so through the sphal
             namespace. That is the setup this device must use.
             arch="32" is mandatory: assemble_vintf rejects a passthrough HAL
             entry without an architecture, and this device has no 64-bit
             userspace at all. -->
        <name>android.hardware.graphics.mapper</name>
        <!-- arch lives on <transport>, not on <hal>: libvintf's
             TransportArchConverter parses it there, and a passthrough
             transport without one is rejected. 32 = this device's only ABI. -->
        <transport arch="32">passthrough</transport>
        <version>2.0</version>
        <interface>
            <name>IMapper</name>
            <instance>default</instance>
        </interface>
    </hal>
    <hal format="hidl">
        <name>android.hardware.health</name>
        <transport>hwbinder</transport>
        <version>2.1</version>
        <interface>
            <name>IHealth</name>
            <instance>default</instance>
            <instance>backup</instance>
        </interface>
    </hal>
    <hal format="hidl">
        <name>android.hardware.keymaster</name>
        <transport>hwbinder</transport>
        <version>4.0</version>
        <interface>
            <name>IKeymasterDevice</name>
            <instance>default</instance>
        </interface>
    </hal>
</manifest>
EOF
cp "$payload/system/vendor/etc/vintf/manifest.xml" "$payload/system/vendor/manifest.xml"

# hws10101u v154: FEATURE_WIFI. SystemServer only starts
# com.android.server.wifi.WifiService when the package manager reports this
# feature. Without it Context.WIFI_SERVICE is null, and LineageOS's
# ProfileTriggerHelper constructor (line 72 -> getActiveSSID()) dereferences it
# and kills system_server with a NullPointerException right after SystemUI has
# started. The vendor WiFi HAL is absent, but HalDeviceManager decides that from
# listManifestByInterface(IWifi) and skips IWifi.getService(retry=true), so the
# service comes up and simply reports WiFi as unavailable.
mkdir -p "$payload/system/etc/permissions"
cat > "$payload/system/etc/permissions/android.hardware.wifi.xml" <<'EOF'
<?xml version="1.0" encoding="utf-8"?>
<permissions>
    <feature name="android.hardware.wifi" />
</permissions>
EOF

# hws10101u v151: the passthrough mapper implementation itself. The p16 image
# may already carry it under /vendor/lib/hw, but the payload pins the same
# build the rest of the graphics stack was tested with, and the /system/lib/hw
# copy covers HAL_LIBRARY_PATH_SYSTEM for clients that cannot use the sphal
# namespace.
mkdir -p "$payload/system/vendor/lib/hw" "$payload/system/lib/hw"
cp "$gfx/system/vendor/lib/hw/android.hardware.graphics.mapper@2.0-impl.so" \
   "$payload/system/vendor/lib/hw/"
cp "$gfx/system/vendor/lib/hw/android.hardware.graphics.mapper@2.0-impl.so" \
   "$payload/system/lib/hw/"

# hws10101u v139 (a): the 76 LineageOS theme RRO packages in
# /system/product/overlay are what StartOverlayManagerService grinds through -
# for each of them OverlayManagerService makes a synchronous binder call to
# idmap2d (verify, then create, which parses framework-res.apk plus the overlay
# apk), and that is the multi-minute phase during which system_server
# disappears. Shadow every apk with a zero-length file in the overlay upper so
# PackageManager fails to parse them and OMS has nothing left to do. Bring-up
# does not need the theme packs; re-enable later on a faster path.
#
# hws10101u v347: keep the six navigation-bar RROs and the gesture-hint overlay
# out of that shadow list.  v139 shadowed *every* apk, so PackageManager never
# parsed com.android.internal.systemui.navbar.*: the three-button bar still
# rendered (framework-res default config_navBarInteractionMode=0), but
# Settings -> System -> Gestures -> System navigation had no overlay to switch,
# and UserManagerService logged all six as "whitelisted but not present" on
# every boot.  Seven overlays cost OMS a few seconds; the other 69 stay hidden.
mkdir -p "$payload/system/product/overlay"
find "$gfx/system/product/overlay" -name "*.apk" | while read -r a; do
    rel=${a#"$gfx/"}
    case "$rel" in
        *"/NavigationBarMode"*|*"/LineageNavigationBarNoHint/"*) continue ;;
    esac
    mkdir -p "$payload/$(dirname "$rel")"
    : > "$payload/$rel"
done

# hws10101u v139 (b): stub audio HAL stack. audioserver SIGSEGVs in
# DevicesFactoryHalInterface::create() because no IDevicesFactory exists at
# all; the tombstone flood from that loop also buries every other diagnosis.
# AOSP's audio service (2.0 passthrough) over the legacy stub HAL is enough for
# AudioFlinger/AudioService to come up.
mkdir -p "$payload/system/vendor/bin/hw" "$payload/system/vendor/lib/hw" \
         "$payload/system/lib" "$payload/system/etc/init"
cp "$gfx/system/vendor/bin/hw/android.hardware.audio.service" \
   "$payload/system/vendor/bin/hw/"
cp "$gfx/system/vendor/lib/hw/android.hardware.audio@2.0-impl.so" \
   "$payload/system/vendor/lib/hw/"
cp "$gfx/system/vendor/lib/hw/audio.primary.default.so" \
   "$payload/system/vendor/lib/hw/"
cp "$gfx/system/lib/android.hardware.audio@2.0.so" \
   "$gfx/system/lib/android.hardware.audio.common@2.0.so" \
   "$gfx/system/lib/android.hardware.audio.common@2.0-util.so" \
   "$gfx/system/lib/libfmq.so" \
   "$payload/system/lib/"

# hws10101u v141: createPreferredImpl() iterated sAudioHALVersions with
# `version != nullptr` - the array is terminated by a null *element*, so the
# loop never stopped and the effects-factory probe crashed in strlen(NULL)
# once the devices loop had nothing to return. Ship the fixed libaudiohal
# (null-checked loop); AudioFlinger null-checks its effects factory, so a
# missing effect HAL is harmless.
cp "$gfx/system/lib/libaudiohal.so" "$payload/system/lib/"
cat > "$payload/system/etc/init/hws-audio.rc" <<'EOF'
service hws-audio-hal /vendor/bin/hw/android.hardware.audio.service
    interface android.hardware.audio@2.0::IDevicesFactory default
    class hal
    user audioserver
    group audio camera drmrpc inet media mediadrm net_bt net_bt_admin net_bw_acct wakelock
    capabilities BLOCK_SUSPEND
    ioprio rt 4
EOF

# hws10101u v126 (a): software keymaster HAL. keystore_main.cpp only promotes a
# registered SOFTWARE-level keymaster to TRUSTED_ENVIRONMENT; with no HAL at all
# it CHECK-fails ("no viable keymaster device found") and abort-loops, which
# takes everything that touches keystore with it. The AOSP default
# keymaster@4.0 service is the software implementation.
mkdir -p "$payload/system/vendor/bin/hw" "$payload/system/vendor/etc/init"
cp "$gfx/system/vendor/bin/hw/android.hardware.keymaster@4.0-service" \
   "$payload/system/vendor/bin/hw/"
# The device image was built on 2026-11-14 and does not contain the keymaster
# 4.0 libraries at all (the linker says: CANNOT LINK EXECUTABLE ...
# library "libkeymaster4.so" not found). Ship the four that are missing; the
# other deps (libkeymaster_portable, libkeymaster_messages, libcrypto) are
# already in the image.
mkdir -p "$payload/system/lib"
cp "$gfx/system/lib/libkeymaster4.so" \
   "$gfx/system/lib/libkeymaster4support.so" \
   "$gfx/system/lib/libpuresoftkeymasterdevice.so" \
   "$gfx/system/lib/android.hardware.keymaster@4.0.so" \
   "$payload/system/lib/"
# Shadow the stock rc with an empty file so the class early_hal definition from
# the system image cannot claim the interface (and so a duplicate-name error is
# impossible); hws-keymaster.rc below starts it from class hal instead.
: > "$payload/system/vendor/etc/init/android.hardware.keymaster@4.0-service.rc"
cat > "$payload/system/etc/init/hws-keymaster.rc" <<'EOF'
service hws-keymaster-4-0 /vendor/bin/hw/android.hardware.keymaster@4.0-service
    interface android.hardware.keymaster@4.0::IKeymasterDevice default
    class hal
    user system
    group system drmrpc
EOF

# hws10101u v130: health HAL. am_crash says system_server dies with
# java.util.NoSuchElementException: "No IHealth service instance among
# [default, backup] is available" from BatteryService; without it every boot
# restarts the framework. AOSP's health@2.1 service is the reference
# implementation (sysfs battery, dummy values without a battery driver).
mkdir -p "$payload/system/vendor/bin/hw" "$payload/system/vendor/etc/init" \
         "$payload/system/lib"
cp "$gfx/system/vendor/bin/hw/android.hardware.health@2.1-service" \
   "$payload/system/vendor/bin/hw/"
cp "$gfx/system/vendor/etc/init/android.hardware.health@2.1-service.rc" \
   "$payload/system/vendor/etc/init/"
cp "$gfx/system/lib/android.hardware.health@2.1.so" \
   "$gfx/system/lib/android.hardware.health@2.0.so" \
   "$payload/system/lib/"

# v132: the health *service* was never the problem - the image already defines
# and starts health-hal-2-1. It aborts with
#   "Cannot find passthrough implementation of health 2.1 HAL for instance default"
# because the passthrough impl library is missing. The 2.1 impl is installed
# with stem android.hardware.health@2.0-impl-2.1, and hw_get_module() looks the
# module up under "<name>.default.so" (plus variant suffixes), so provide the
# real file once and symlink every name that can be asked for.
mkdir -p "$payload/system/vendor/lib/hw"
impl_src="$gfx/system/vendor/lib/hw/android.hardware.health@2.0-impl-2.1.so"
# v133: the first-stage payload copier only handles regular files and dirs -
# symlinks are skipped silently, so v132's ".so" alias never reached the
# overlay and libhidlbase's findFiles(prefix="android.hardware.health@2.1-impl",
# ".so") found nothing. Ship real copies under both names instead.
cp "$impl_src" "$payload/system/vendor/lib/hw/"
cp "$impl_src" "$payload/system/vendor/lib/hw/android.hardware.health@2.1-impl.so"

# hws10101u v126 (b): keep the gralloc mapper passthrough. If any rc starts the
# binderized android.hardware.graphics.mapper@2.0-service, libui aborts every
# GraphicBuffer with "gralloc-mapper must be in passthrough mode" and
# surfaceflinger dies in a loop. Blank the rc in both places it can live.
mkdir -p "$payload/system/vendor/etc/init" "$payload/system/etc/init"
: > "$payload/system/vendor/etc/init/android.hardware.graphics.mapper@2.0-service.rc"
: > "$payload/system/etc/init/android.hardware.graphics.mapper@2.0-service.rc"

# The USB serial relay loses everything written while the host has the port
# closed, so one early logcat dump is not enough while services are
# crash-looping. Keep dumping the crash buffer into kmsg for ~2 minutes.
mkdir -p "$payload/system/bin"
cat > "$payload/system/bin/hws-crashdump.sh" <<'EOF'
#!/system/bin/sh
# Dump the crash buffer plus the two buffers that actually explain why
# system_server disappears: the events buffer (am_proc_died / am_kill) and the
# main buffer (Watchdog, SystemServer, AudioService, Zygote).
# hws10101u v158: /dev/kmsg rejects a single write() larger than 1024 bytes
# with EINVAL. cat/head/ls write in 4 KiB (or buffered) chunks, so every
# multi-line dump silently vanished ("cat: xwrite: Invalid argument"). Emit
# one line per echo, which is one small write.
dump_lines() {
    _prefix="$1"
    _max="$2"
    _n=0
    while IFS= read -r _l; do
        echo "$_prefix$_l"
        _n=$((_n + 1))
        [ "$_n" -ge "$_max" ] && break
    done
}

i=0
last_sui=""
last_asig=""
anr_show_set=""
# hws10101u v166: AppErrors.handleShowAnrUi() kills the app outright when
# canShowErrorDialogs() is false (which is the case early in boot):
#     if (canShowErrorDialogs() || showBackground) showAnrDialogs();
#     else killAppAtUsersRequest(proc);   // "user request after error"
# SystemUI's SystemUIService onCreate needs more than the 20s fg service
# timeout on this CPU, so AMS kept killing it mid-start. Setting
# anr_show_background makes the dialog branch run instead of the kill, so the
# process survives long enough to finish starting. Retry until SettingsProvider
# is reachable.
while [ "$i" -lt 60 ]; do
    sleep 10
    if [ "$anr_show_set" != "1" ]; then
        r=$(timeout 5 settings put secure anr_show_background 1 2>&1)
        if [ -z "$r" ]; then
            anr_show_set=1
            echo "hws-anr-show: anr_show_background=1 applied"
        else
            echo "hws-anr-show: retry: $r"
        fi
    fi
    if [ "$i" -eq 0 ] || [ $((i % 6)) -eq 0 ]; then
        echo "hws-ps:"; ps -A -o pid,ppid,stat,name 2>&1 | sed -n '30,200p'
        ssvmPid=$(pidof system_server 2>/dev/null)
        if [ -n "$ssvmPid" ]; then
            echo "hws-ss-threads: pid=$ssvmPid threads=$(ls /proc/$ssvmPid/task | wc -l)"
            for t in /proc/$ssvmPid/task/*; do
                tid=${t##*/}
                echo "  tid=$tid st=$(awk '{print $3}' $t/stat 2>/dev/null) \
wchan=$(cat $t/wchan 2>/dev/null) comm=$(cat $t/comm 2>/dev/null)"
            done
        else
            echo "hws-ss-threads: system_server NOT RUNNING"
        fi
    fi
    if [ "$i" -eq 0 ]; then
        echo "hws-p11:"; grep -w mmcblk0p11 /proc/partitions 2>&1
        echo "hws-mem:"; cat /proc/meminfo 2>/dev/null | head -3
    fi

    # hws10101u v182: performance forensics. (1) What the eMMC bus actually
    # negotiated (clock, width, timing); (2) raw sequential read throughput;
    # (3) mmc interrupt counts; (4) PMCTRL PLL registers to decode the CPU
    # clock; (5) the input devices.
    if [ "$i" -eq 0 ]; then
        mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null
        echo "hws-mmc-ios:"
        cat /sys/kernel/debug/mmc0/ios 2>&1 | dump_lines "mmc: " 25
        echo "hws-input:"
        grep -aE "Name=|Handlers=|ABS" /proc/bus/input/devices 2>&1 | dump_lines "inp: " 30
        echo "hws-pll:"
        for a in 0xFCA08010 0xFCA08014 0xFCA08018 0xFCA0801C 0xFCA08020 0xFCA08028; do
            echo "pll: $a = $(devmem $a 2>&1)"
        done
    fi
    if [ "$i" -eq 1 ]; then
        echo "hws-cpu: $(/system/bin/cpuprobe 2>&1)"
        echo "hws-cpu2: $(/system/bin/cpuprobe 2>&1)"
        echo "hws-dd: begin"
        t0=$(date +%s)
        dd if=/dev/block/mmcblk0p16 of=/dev/null bs=1M count=64 2>&1 | dump_lines "dd: " 5
        t1=$(date +%s)
        echo "hws-dd: 64MiB in $((t1 - t0))s"
        echo "hws-intr:"
        grep -aiE "mmc|dwmmc" /proc/interrupts 2>&1 | dump_lines "intr: " 6
        echo "hws-diskstats:"
        grep -a mmcblk0 /proc/diskstats 2>&1 | dump_lines "ds: " 4
    fi

    # hws10101u v179: dump the previous boot's pstore/ramoops console tail so a
    # panic in this image can be read on the next boot without rebuilding.
    if [ "$i" -eq 0 ]; then
        for p in /sys/fs/pstore/dmesg-ramoops-*; do
            [ -f "$p" ] || continue
            echo "hws-pstore: $p size=$(stat -c %s "$p" 2>/dev/null)"
            tail -120 "$p" 2>&1 | dump_lines "pst-t: " 120
        done
    fi

    # hws10101u v168: SystemUI's main thread spends its whole 20s service
    # timeout in __lock_page_killable, faulting ~100 MB of SystemUI.apk /
    # SystemUI.odex / framework-res.apk / services.jar in from this eMMC while
    # system_server is still doing boot I/O. Warm those files into page cache
    # before SystemUI starts (~150s) and widen the readahead window; after that
    # its class loading hits memory instead of the disk.
    if [ "$i" -eq 1 ]; then
        echo "hws-ra: $(blockdev --setra 4096 /dev/block/mmcblk0 2>&1; echo rc=$?)"
    fi
    # hws10101u v169: stop the boot animation as soon as it is up. It is
    # rendered by SwiftShader at 1920x1200 on this CPU, and SystemUI's main
    # thread was blocked for tens of seconds in a synchronous binder call
    # (BINDER_WRITE_READ) while the compositor was busy animating. Killing the
    # animation frees the compositor and the CPU.
    if [ "$i" -eq 2 ]; then
        echo "hws-bootanim-exit: $(setprop service.bootanim.exit 1 2>&1; echo rc=$?)"
        echo "hws-bootanim-stop: $(setprop ctl.stop bootanim 2>&1; echo rc=$?)"
    fi
    # Binder pending-transaction dump: shows who SystemUI's main thread is
    # waiting for (target pid and transaction code).
    if [ "$i" -eq 5 ]; then
        mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null
        sui=$(pidof com.android.systemui 2>/dev/null)
        if [ -n "$sui" ] && [ -r /sys/kernel/debug/binder/transactions ]; then
            echo "hws-btx: systemui=$sui"
            grep -aE "(^| )$sui:" /sys/kernel/debug/binder/transactions 2>&1 | dump_lines "btx: " 40
        fi
    fi
    if [ "$i" -eq 3 ]; then
        echo "hws-warm: begin"
        for f in \
            /system/system_ext/priv-app/SystemUI/SystemUI.apk \
            /system/system_ext/priv-app/SystemUI/oat/arm/SystemUI.odex \
            /system/framework/framework-res.apk \
            /system/framework/services.jar; do
            if [ -f "$f" ]; then
                t0=$(date +%s)
                cat "$f" > /dev/null 2>&1
                echo "hws-warm: $(basename "$f") $(( $(date +%s) - t0 ))s"
            fi
        done
        echo "hws-mem-after-warm:"; head -4 /proc/meminfo 2>&1
        echo "hws-warm: done"
    fi
    echo "hws-crashdump: sample $i"
    echo "hws-df:"; df -h /data /cache 2>&1 | tail -3
    # hws10101u v157: SystemUI dies with a native SIGSEGV (hws10101u FAULT
    # lines, ip in the 0x7c/0xa3 range, addr=0) and no tombstone ever shows up.
    # Print the tombstone directory state and core_pattern to see whether
    # tombstoned can write at all, and dump the newest file with its backtrace.
    echo "hws-tombdir:"
    ls -ld /data/tombstones /data/anr 2>&1 | dump_lines "td: " 10
    ls -la /data/tombstones 2>&1 | dump_lines "tf: " 12
    echo "hws-core_pattern: $(cat /proc/sys/kernel/core_pattern 2>&1)"
    ts=$(ls -t /data/tombstones/tombstone_* 2>/dev/null | head -1)
    if [ -n "$ts" ]; then
        echo "hws-tombstone: $ts $(stat -c %y "$ts" 2>/dev/null) size=$(stat -c %s "$ts" 2>/dev/null)"
        head -30 "$ts" 2>&1
        grep -a -m1 -A40 "backtrace:" "$ts" 2>&1
    else
        echo "hws-tombstone: none"
    fi
    # The fault ip only becomes useful with the library map of the process that
    # crashed. Dump maps once per new SystemUI pid, before that instance dies.
    # hws10101u v163: same probes plus SystemUI's own log lines and an
    # /data/anr listing. The AOT offsets in SystemUI.odex cannot be symbolized
    # on the host (oatdump needs the /system dex paths), so the Java-level story
    # has to come from logcat and the AMS ANR trace. Identify a new ANR trace by
    # size, not mtime: the wall clock may be frozen at build date.
    sui=$(pidof com.android.systemui 2>/dev/null)
    if [ -n "$sui" ]; then
        echo "hws-sui-main: pid=$sui st=$(awk '{print $3}' /proc/$sui/stat 2>/dev/null) wchan=$(cat /proc/$sui/wchan 2>/dev/null) comm=$(cat /proc/$sui/comm 2>/dev/null)"
        sc=$(cat /proc/$sui/syscall 2>/dev/null)
        [ -n "$sc" ] && echo "hws-sui-main-sc: $sc"
        if [ "$sui" != "$last_sui" ]; then
            echo "hws-maps: systemui pid=$sui"
            timeout 4 cat /proc/$sui/maps 2>&1 | dump_lines "mp: " 220
            last_sui=$sui
        fi
        /system/bin/logcat.real -d -b main -b system -t 200 -v brief -s SystemUI:* KeyguardServiceDelegate:* StatusBar:* 2>&1 | dump_lines "sui-log: " 200
        echo "hws-sigquit: systemui pid=$sui"
        kill -3 "$sui" 2>&1
        sleep 2
        /system/bin/logcat.real -d -b main -b system -b crash -t 400 -v brief -s art:* 2>&1 | dump_lines "art: " 400
    fi
    echo "hws-anr-dir:"
    ls -la /data/anr 2>&1 | dump_lines "af: " 15
    # hws10101u v165: app ANRs are written to /data/anr/anr_<date>-<time>-<ms>,
    # while trace_XX are tombstoned/watchdog dumps. Selecting trace_* was why the
    # SystemUI main-thread stack never showed up in the extraction.
    anr=$(ls -t /data/anr/anr_* 2>/dev/null | head -1)
    [ -z "$anr" ] && anr=$(ls -t /data/anr/trace_* 2>/dev/null | head -1)
    if [ -n "$anr" ]; then
        asig=$(stat -c %s "$anr" 2>/dev/null)
        if [ "$asig" != "$last_asig" ]; then
            echo "hws-anr: $anr size=$asig"
            grep -a -m1 "Classes initialized" "$anr" 2>&1 | dump_lines "sui-anr-hdr: " 3
            # The full process section is ~3000 lines and the thread list sits
            # behind the GC histograms, so extract the threads by name instead.
            awk '/^"main"/{f=1} f{print} f&&/^$/{exit}' "$anr" 2>&1 | dump_lines "sui-main-stk: " 160
            awk '/^"RenderThread"/{f=1} f{print} f&&/^$/{exit}' "$anr" 2>&1 | dump_lines "sui-render-stk: " 100
            awk '/^"Signal Catcher"/{f=1} f{print} f&&/^$/{exit}' "$anr" 2>&1 | dump_lines "sui-sig-stk: " 60
            awk '/^"ImageWallpaper"/{f=1} f{print} f&&/^$/{exit}' "$anr" 2>&1 | dump_lines "sui-wall-stk: " 60
            last_asig=$asig
        fi
    fi
    if [ "$i" -eq 2 ]; then
        # system_server goes silent after StartOverlayManagerService: ask ART
        # for a full thread dump (SIGQUIT) and dump the logs unfiltered once so
        # the stack and everything around it are visible.
        ssvmPid=$(pidof system_server 2>/dev/null)
        echo "hws-threaddump: pid=$ssvmPid"
        [ -n "$ssvmPid" ] && kill -3 "$ssvmPid" 2>&1
        sleep 6
        /system/bin/logcat.real -d -b system -b main -t 600 -v brief 2>&1
    fi
    /system/bin/logcat.real -d -b crash -t 60 -v brief 2>&1
    /system/bin/logcat.real -d -b events -t 60 -v brief \
        -s am_proc_died:* am_crash:* am_kill:* am_anr:* am_proc_start:* 2>&1
    /system/bin/logcat.real -d -b main -t 120 -v brief \
        -s SystemServer:* SystemServerTiming:* ActivityManager:* Watchdog:* \
           Zygote:* AndroidRuntime:* AudioService:* lmkd:* AudioFlinger:* \
           PackageManager:* OverlayManagerService:* ActivityTaskManager:* \
           WindowManager:* installd:* 2>&1
    i=$((i + 1))
done
EOF
chmod 0755 "$payload/system/bin/hws-crashdump.sh"

# hws10101u v183: tiny static ARM microbenchmark (no libc) to measure runtime
# integer throughput. BogoMIPS is only the early-boot calibration; this tells
# whether the A9s stay at the bootloader clock or the MCU raises them.
cp "$kbuild/cpuprobe" "$payload/system/bin/cpuprobe"
chmod 0755 "$payload/system/bin/cpuprobe"
cat > "$payload/system/etc/init/hws10101u-crashdump.rc" <<'EOF'
service hws-crashdump /system/bin/sh /system/bin/hws-crashdump.sh
    class hws_diag
    user root
    group root
    oneshot
    stdio_to_kmsg
EOF

# hws10101u v121: ship the colour-fixed gralloc HAL. The p15 cache payload
# still carries the old build that swaps R/B on the CPU, and cache files are
# copied into the overlay *after* the ramdisk payload, so it would win under the
# name gralloc.default.so. hw_get_module() resolves a variant name first
# (ro.hardware / ro.product.board are both "hws10101u", ro.board.platform is
# "k3v2"), so the fixed module under those names is what actually loads.
mkdir -p "$payload/system/lib/hw"
cp "$gfx/system/vendor/lib/hw/gralloc.default.so" \
   "$payload/system/lib/hw/gralloc.hws10101u.so"
cp "$gfx/system/vendor/lib/hw/gralloc.default.so" \
   "$payload/system/lib/hw/gralloc.k3v2.so"

# hws10101u v123: hw_get_module() searches /odm, then /vendor, then /system.
# /vendor is the system image's /system/vendor, and its gralloc.default.so (built
# before the R/B fix) was winning over the overlay's /system/lib/hw copy - that
# is why the CPU swap never took effect. Shadow the default name where it
# actually wins as well.
mkdir -p "$payload/system/vendor/lib/hw"
cp "$gfx/system/vendor/lib/hw/gralloc.default.so" \
   "$payload/system/vendor/lib/hw/gralloc.default.so"

# hws10101u v231: deliver the patched etnaviv driver (linear render-target
# resolve in etna_flush; Android's RenderEngine FBO path never calls
# pipe->flush_resource, so the client target stayed black). The driver does
# not fit the boot partition uncompressed, so ship it gzip'd and let an
# early-init script swap it into the writable overlay before any service
# starts. gzip is a toybox applet on this image.
gzip -9 -n -c "$gfx/system/vendor/lib/dri/gallium_dri.so" \
    > "$payload/system/etc/hws-etnaviv-resolve.gz"
gzip -9 -n -c "$gfx/system/vendor/lib/hw/hwcomposer.default.so" \
    > "$payload/system/etc/hws-hwc.gz"
gzip -9 -n -c "$gfx/system/vendor/lib/hw/gralloc.default.so" \
    > "$payload/system/etc/hws-gralloc.gz"
gzip -9 -n -c "$gfx/system/vendor/lib/hw/android.hardware.graphics.mapper@2.0-impl.so" \
    > "$payload/system/etc/hws-mapper.gz"
# hws10101u v242: the EGL/GLES frontend too, so Mesa changes never need a
# recovery trip through the p15 cache payload again.
gzip -9 -n -c "$gfx/system/vendor/lib/egl/libGLES_mesa.so" \
    > "$payload/system/etc/hws-mesa-egl.gz"
cat > "$payload/system/bin/hws-install-gpu-fix.sh" <<'EOF'
#!/system/bin/sh
# hws10101u: install the patched etnaviv driver into the overlay upper.
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null
exec 1>/dev/kmsg 2>&1
# hws10101u v322: the Nov-28 cache payload carries a 766-byte /system/bin/logcat
# wrapper that ignores its arguments, so every tool that calls logcat gets the
# same fixed dump (this is why the v297 crash probe never reached its memory
# line).  Delete the overlay copy; the image's real logcat in the lower layer
# becomes visible again.  logcat.real stays because the probes call it directly.
rm -f /system/bin/logcat
# hws10101u v247: the instrumented Mesa prints HWSCTX lines straight to
# /dev/kmsg, which devtmpfs creates as 0600 root. SurfaceFlinger runs as
# system, so relax it here while init is still root.
chmod 0666 /dev/kmsg 2>/dev/null && echo "<hwsgpu: /dev/kmsg is 0666>"
# hws10101u v353: the EDC driver can checksum the buffer the panel scans.
# Turn it on so the serial log shows whether a black screen is black content
# (sum=0) or a wrong buffer/stride (sum != 0).
for f in /sys/module/*/parameters/scan_probe; do
    [ -w "$f" ] && echo 1 > "$f" && echo "<hwsgpu: scan_probe $f>"
done
# hws10101u: the misc device may come up as 0600 root (ueventd's default),
# which is useless to SurfaceFlinger. Create/relax it here while still root.
if [ -r /sys/class/misc/hwsfbheap/dev ]; then
    mm=$(cat /sys/class/misc/hwsfbheap/dev)
    [ -e /dev/hwsfbheap ] || mknod /dev/hwsfbheap c ${mm%:*} ${mm#*:}
    chmod 0666 /dev/hwsfbheap
    echo "<hwsgpu: fbheap node $(ls -l /dev/hwsfbheap)>"
else
    echo "<hwsgpu: no /sys/class/misc/hwsfbheap/dev>"
fi
# hws10101u v234: the gralloc/mapper pair also has to be refreshed (the handle
# gained the scanout physical address), and the cache payload's copies are
# older.  Same delivery trick: gzip in the boot payload, expand at late-init.
install_gz() {
    src=$1
    [ -f "$src" ] || return 0
    shift
    for dst in "$@"; do
        [ -e "$dst" ] || continue
        rm -f "$dst.hwsnew"
        if gzip -dc "$src" > "$dst.hwsnew" 2>/dev/null; then
            chmod 0644 "$dst.hwsnew"
            mv "$dst.hwsnew" "$dst"
            echo "<hwsgpu: installed $dst bytes=$(wc -c < "$dst")>"
        else
            echo "<hwsgpu: gunzip failed for $dst>"
            rm -f "$dst.hwsnew"
        fi
    done
}
install_gz /system/etc/hws-gralloc.gz \
    /system/lib/hw/gralloc.default.so /system/lib/hw/gralloc.hws10101u.so \
    /system/lib/hw/gralloc.k3v2.so \
    /system/vendor/lib/hw/gralloc.default.so \
    /system/vendor/lib/hw/gralloc.hws10101u.so \
    /system/vendor/lib/hw/gralloc.k3v2.so
# hws10101u v252: the HWC module does not exist in the system image at all
# (the composer service logs "falling back to gralloc module"), so write it
# even when the destination is absent - only the directory has to exist.
install_gz_new() {
    src_gz=$1
    [ -f "$src_gz" ] || return 0
    shift
    for dst in "$@"; do
        d=$(dirname "$dst")
        [ -d "$d" ] || continue
        rm -f "$dst.hwsnew"
        if gzip -dc "$src_gz" > "$dst.hwsnew" 2>/dev/null; then
            chmod 0644 "$dst.hwsnew"
            mv "$dst.hwsnew" "$dst"
            echo "<hwsgpu: installed $dst bytes=$(wc -c < "$dst")>"
        else
            echo "<hwsgpu: gunzip failed for $dst>"
            rm -f "$dst.hwsnew"
        fi
    done
}
install_gz_new /system/etc/hws-hwc.gz \
    /system/lib/hw/hwcomposer.default.so \
    /system/vendor/lib/hw/hwcomposer.default.so
install_gz /system/etc/hws-mapper.gz \
    /system/lib/hw/android.hardware.graphics.mapper@2.0-impl.so \
    /system/vendor/lib/hw/android.hardware.graphics.mapper@2.0-impl.so
install_gz /system/etc/hws-mesa-egl.gz \
    /system/lib/egl/libGLES_mesa.so \
    /system/vendor/lib/egl/libGLES_mesa.so \
    /system/vendor/lib/egl/libEGL_mesa.so \
    /system/vendor/lib/egl/libGLESv2_mesa.so \
    /system/vendor/lib/egl/libGLESv1_CM_mesa.so
setprop persist.hws.fbswap 0
# hws10101u v257: HWC overlay needs the layer buffers in physically contiguous
# memory, because EDC has no IOMMU.  This routes every gralloc allocation
# through the CMA heap (cma=256M in the kernel cmdline).
setprop persist.hws.gralloc_cma 1
src=/system/etc/hws-etnaviv-resolve.gz
[ -f "$src" ] || { echo "<hwsgpu: missing $src>"; exit 0; }
for dst in /system/lib/egl/etnaviv_dri.so \
           /system/vendor/lib/dri/etnaviv_dri.so \
           /vendor/lib/dri/etnaviv_dri.so; do
    [ -e "$dst" ] || continue
    rm -f "$dst.hwsnew"
    if gzip -dc "$src" > "$dst.hwsnew" 2>/dev/null; then
        chmod 0644 "$dst.hwsnew"
        mv "$dst.hwsnew" "$dst"
        echo "<hwsgpu: installed $dst bytes=$(wc -c < "$dst")>"
    else
        echo "<hwsgpu: gunzip failed for $dst>"
        rm -f "$dst.hwsnew"
    fi
done
echo "<hwsgpu: install done>"
EOF
chmod 0755 "$payload/system/bin/hws-install-gpu-fix.sh"
cat > "$payload/system/etc/init/hws-install-gpu-fix.rc" <<'EOF'
# hws10101u: run synchronously before class_start core so SurfaceFlinger's
# Mesa loader never sees the unpatched driver. exec blocks init until done.
on late-init
    exec - root root -- /system/bin/hws-install-gpu-fix.sh
EOF

# hws10101u v246: effective GPU fill-rate benchmark.  The DVFS request register
# reads back 0x0000C182 (480 MHz) yet a 131 ms composite job is physically
# implausible at that clock, so measure Mpix/s through the same Mesa/etnaviv
# path the compositor uses.  Runs once after boot_completed, prints BENCH:.
cp "$gfx/system/vendor/bin/hws_gpu_fill_bench" \
   "$payload/system/bin/hws_gpu_fill_bench"
chmod 0755 "$payload/system/bin/hws_gpu_fill_bench"
cat > "$payload/system/etc/init/hws-gpu-fill-bench.rc" <<'EOF'
service hws-gpu-fill-bench /system/bin/hws_gpu_fill_bench
    class late_start
    user root
    group root graphics
    oneshot
    stdio_to_kmsg
    disabled

on property:sys.hws.diag=1
    start hws-gpu-fill-bench
EOF

# hws10101u v249: the dma-buf FBO path test decides objectively whether the PE
# really writes a linear surface (test D: clear a dma-buf EGLImage FBO, then
# glReadPixels it).  If D-cpu reports the clear colour, rendering straight into
# the scanout buffer works and the 61 ms tiled->linear resolve is gone.
cp "$gfx/system/vendor/bin/hws_gpu_path_test" "$payload/system/bin/hws_gpu_path_test"
chmod 0755 "$payload/system/bin/hws_gpu_path_test"
cat > "$payload/system/etc/init/hws-gpu-path-test.rc" <<'EOF'
service hws-gpu-path-test /system/bin/hws_gpu_path_test
    class late_start
    user root
    group root graphics
    oneshot
    stdio_to_kmsg
    disabled

on property:sys.hws.diag=1
    start hws-gpu-path-test
EOF

# hws10101u v255: the composer service segfaults ~148 s after boot with our
# HWC loaded.  A tombstone carries the backtrace, so dump the newest one to
# kmsg shortly after boot_completed (and again later, in case the crash
# happens after the first dump).
cat > "$payload/system/bin/hws-tombstone.sh" <<'EOF'
#!/system/bin/sh
exec 1>/dev/kmsg 2>&1
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null
i=0
while [ $i -lt 6 ]; do
    t=$(ls -t /data/tombstones/tombstone_* 2>/dev/null | head -1)
    if [ -n "$t" ]; then
        echo "<hwstomb: dumping $t size=$(stat -c %s "$t" 2>/dev/null)>"
        head -c 12000 "$t" 2>/dev/null
        echo "<hwstomb: end>"
    else
        echo "<hwstomb: no tombstone yet>"
    fi
    i=$((i + 1))
    sleep 40
done
EOF
chmod 0755 "$payload/system/bin/hws-tombstone.sh"
cat > "$payload/system/etc/init/hws-tombstone.rc" <<'EOF'
service hws-tombstone /system/bin/sh /system/bin/hws-tombstone.sh
    class late_start
    user root
    group root
    oneshot
    stdio_to_kmsg
    disabled

on property:sys.hws.diag=1
    start hws-tombstone
EOF

# hws10101u v288: load probe.  The setup wizard takes seconds per tap and ANRs,
# and the question is whether the loader is CPU, GPU or eMMC.  Every 5 s this
# prints loadavg, CPU idle, the top CPU consumers, the number of tasks stuck in
# D state (I/O) and the GPU counters, so one reproduction answers it.
cp "$kbuild/hws-load-probe.sh" "$payload/system/bin/hws-load-probe.sh"
chmod 0755 "$payload/system/bin/hws-load-probe.sh"
cat > "$payload/system/etc/init/hws-load-probe.rc" <<'EOF'
service hws-load-probe /system/bin/sh /system/bin/hws-load-probe.sh
    class late_start
    user root
    group root
    oneshot
    stdio_to_kmsg
    disabled

on property:sys.hws.diag=1
    start hws-load-probe
EOF

# hws10101u v295: lightweight ANR probe (see the script for why it is small).
cp "$kbuild/hws-anr-probe.sh" "$payload/system/bin/hws-anr-probe.sh"
chmod 0755 "$payload/system/bin/hws-anr-probe.sh"
cat > "$payload/system/etc/init/hws-anr-probe.rc" <<'EOF'
service hws-anr-probe /system/bin/sh /system/bin/hws-anr-probe.sh
    class late_start
    user root
    group root
    oneshot
    stdio_to_kmsg
    disabled

on property:sys.boot_completed=1
    start hws-anr-probe
EOF

# hws10101u v297: crash + memory probe.  v296 proved no new /data/anr files are
# written while the UI keeps popping dialogs, so the frames are either Java
# crashes (crash log buffer) or native crashes (tombstones).  Pure observation.
cp "$kbuild/hws-crash-probe.sh" "$payload/system/bin/hws-crash-probe.sh"
chmod 0755 "$payload/system/bin/hws-crash-probe.sh"
cat > "$payload/system/etc/init/hws-crash-probe.rc" <<'EOF'
service hws-crash-probe /system/bin/sh /system/bin/hws-crash-probe.sh
    class late_start
    user root
    group root
    oneshot
    stdio_to_kmsg
EOF

# hws10101u v321: capture the SystemUI native crash.  v297's crash probe
# blocks in "logcat -b events -d" on this image (its <hwsmm> line never
# appeared), so this probe reads files only: the pid's maps (to turn the
# kernel's FAULT ip into lib+offset) and the newest tombstone header/backtrace
# (debuggerd names the crash library in frame #00).
cp "$kbuild/hws-sui-probe.sh" "$payload/system/bin/hws-sui-probe.sh"
chmod 0755 "$payload/system/bin/hws-sui-probe.sh"
cat > "$payload/system/etc/init/hws-sui-probe.rc" <<'EOF'
service hws-sui-probe /system/bin/sh /system/bin/hws-sui-probe.sh
    class late_start
    user root
    group root
    oneshot
    stdio_to_kmsg
EOF

# hws10101u v325: deliver the app_widgets feature XML through the overlay
# payload instead of waiting for the next system-image flash.  Without it
# SystemServer never starts AppWidgetService, AppWidgetManager.getInstance()
# returns null and Trebuchet crash-loops in WidgetManagerHelper.getAllProviders().
mkdir -p "$payload/system/etc/permissions"
cp /home/thebrokenmirror/lineage18.1/frameworks/native/data/etc/android.software.app_widgets.xml \
   "$payload/system/etc/permissions/"

# hws10101u v298: compressed swap + low-RAM profile.
#   * zram is set up from a oneshot service (the node may need mknod).
#   * ro.config.low_ram is set from early-init: the framework reads it when
#     ActivityManager initialises, long before anything else could set it.
#     Without it a 768 MB board is configured like a 2 GB one and every app
#     plus SystemUI competes for the same pages.
#   * the HWUI caches are the per-process graphics memory knobs (texture and
#     layer cache are the two that matter on a big-panel tablet).
cp "$kbuild/hws-zram.sh" "$payload/system/bin/hws-zram.sh"
chmod 0755 "$payload/system/bin/hws-zram.sh"
cat > "$payload/system/etc/init/hws-zram.rc" <<'EOF'
service hws-zram /system/bin/sh /system/bin/hws-zram.sh
    class late_start
    user root
    group root
    oneshot
    stdio_to_kmsg
    disabled

# hws10101u v367: swap has to exist BEFORE zygote starts.
#
# v366b's log: MemFree 21 MB / SwapTotal 0 at t=120 s, and at t=345.8 s
#   init: Service 'zygote' (pid 245) received signal 9
# zygote was SIGKILLed by userspace lmkd (ro.config.low_ram=true, no swap),
# init ran zygote's onrestart chain and the framework came up from scratch, so
# the boot animation never ended.  The old trigger could never help: it waited
# for sys.boot_completed=1, which is exactly the event that never happens.
# post-fs-data fires at t=16.4 s, zygote at 17.5 s, so swap is in place for the
# whole of the package scan and the launcher start.
on post-fs-data
    start hws-zram

# Kept as a fallback: the script exits early when zram is already active.
on property:sys.boot_completed=1
    start hws-zram
EOF

# ---- 2. keep the framework out of lmkd's kill set --------------------------
cat > "$payload/system/bin/hws-oom-protect.sh" <<'EOF'
#!/system/bin/sh
# hws10101u v367: keep the framework out of lmkd's candidate set.
#
# v366b's serial log has "init: Service 'zygote' (pid 245) received signal 9" at
# t=345.8 s.  init issued no stop/kill command, the kernel printed no
# "Out of memory", and none of our scripts kill anything, so the SIGKILL came
# from userspace lmkd.  A second process (pid 1011) died two seconds earlier:
#   binder: send failed reply for transaction 32134 to 1011:1011
#
# Pinning oom_score_adj to -1000 removes zygote, system_server and
# surfaceflinger from lmkd's kill candidates and from the kernel OOM killer.
# Whatever lmkd picks instead is an app the user can relaunch.
exec 1>/dev/kmsg 2>&1

pin() {
    [ -n "$1" ] || return 0
    [ -w "/proc/$1/oom_score_adj" ] || return 0
    echo -1000 > "/proc/$1/oom_score_adj" 2>/dev/null || return 0
    return 0
}

first=1
while true; do
    for name in system_server surfaceflinger; do
        for p in $(pidof "$name" 2>/dev/null); do
            pin "$p"
        done
    done
    # zygote's threads keep the Java main thread name "main" (app_process does
    # not set argv0 to zygote on this build), so pidof zygote finds nothing.
    # Match the command line instead; only the few candidates are read, so
    # this costs a handful of forks per pass.
    for p in $(pidof main 2>/dev/null) $(pidof zygote 2>/dev/null); do
        c=$(tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null)
        case "$c" in
            *--zygote*) pin "$p" ;;
        esac
    done
    # hws10101u v370: no Watchdog neutralisation.  v368's kill -STOP froze
    # every thread (SIGSTOP is process-directed) and v369's kill -9 took
    # system_server down ~0.3-0.7 s later, after which zygote exited with
    # "Exit zygote because system server has died".  The stall itself is
    # ART verifying framework.jar at runtime - this image has no
    # /system/framework/boot.* and no oat/arm/framework.odex - so v370
    # removes the verification with dalvik.vm.extra-opts=-Xverify:none.

    if [ -n "$first" ]; then
        first=
        echo "<hws-oom: protect loop running>"
    fi
    sleep 4
done
EOF
chmod 0755 "$payload/system/bin/hws-oom-protect.sh"
cat > "$payload/system/etc/init/hws-oom-protect.rc" <<'EOF'
service hws-oom-protect /system/bin/sh /system/bin/hws-oom-protect.sh
    class late_start
    user root
    group root
    disabled

on post-fs-data
    start hws-oom-protect
EOF
cat > "$payload/system/etc/init/hws-lowram.rc" <<'EOF'
# hws10101u: 768 MB usable DRAM, no swap -> Android Go style memory policy.
on early-init
    setprop ro.config.low_ram true
    setprop ro.config.zram true
    setprop ro.hwui.texture_cache_size 24
    setprop ro.hwui.layer_cache_size 8
    setprop ro.hwui.path_cache_size 4
    setprop ro.hwui.gradient_cache_size 0.5
    setprop ro.hwui.r_buffer_cache_size 4
    setprop ro.hwui.drop_shadow_cache_size 2
EOF

# hws10101u v313: the rebuilt image ships its own audio / lights / keymaster
# HAL services and audioserver.rc starts vendor.audio-hal by name, so "disabled"
# is not enough to keep a second copy from racing ours for the same interface.
# Every loser LOG(FATAL)s ("Check failed: status == STATUS_OK") and the crash
# loop keeps debuggerd busy while audioserver SIGSEGVs in
# AudioFlinger::AudioFlinger() - which is what starves system_server's main
# thread until the watchdog kills it.
#
# /system/etc/init is parsed before /vendor/etc/init, so redefining the three
# services here wins.  Their exec path is deliberately invalid: an explicit
# "start vendor.audio-hal" then fails at execve instead of registering a second
# factory.  The real HALs come from the payload's own hws-*.rc services.
cat > "$payload/system/etc/init/hws-hal-mask.rc" <<'EOF'
service vendor.audio-hal /vendor/bin/hw/.hws-masked-off
    class hal
    user audioserver
    disabled

service vendor.light-default /vendor/bin/hw/.hws-masked-off
    class hal
    user nobody
    disabled

service vendor.keymaster-4-0 /vendor/bin/hw/.hws-masked-off
    class early_hal
    user system
    disabled
EOF

# hws10101u v317: binder device permissions.
#
# device/huawei/hws10101u/rootdir/ueventd.hws10101u.rc only carries a rule for
# /dev/binder.  With binderfs the kernel creates binder/hwbinder/vndbinder as
# 0600 root:root, and every vendor HAL runs as a non-root user (audioserver,
# system, nobody).  They cannot open /dev/vndbinder at all, so addService() in
# registerPassthroughServiceImplementation fails ("Check failed: status ==
# STATUS_OK"), nothing registers, and audioserver's AudioFlinger constructor
# dereferences the null DevicesFactoryHal (AudioFlinger.cpp:214).  Same for the
# lights HAL, which is why it abort-loops as nobody.
#
# post-fs runs before class hal starts, so the modes are right by the time any
# HAL comes up.
cat > "$payload/system/etc/init/hws-binder-perms.rc" <<'EOF'
on post-fs
    chmod 0666 /dev/binderfs/binder
    chmod 0666 /dev/binderfs/hwbinder
    chmod 0666 /dev/binderfs/vndbinder
    chmod 0666 /dev/binder
    chmod 0666 /dev/hwbinder
    chmod 0666 /dev/vndbinder
EOF


# Fresh diagnostic ramdisk around the validated v66 relay init.
python3 -I "$kbuild/los18-firststage-ramdisk.py" create "$old/ramdisk.cpio" \
    "$old/usr/initramfs_data.cpio.gz" "$old/arch/arm/boot/compressed/piggy.gzip" \
    "$v21" "$init" "$out/ramdisk.cpio" "$payload"

# hws10101u v178: touch + power + volume with the corrected 5.4 chained-IRQ
# handler signature (the 3.18 two-argument form made r1 the desc pointer and
# faulted at 0x30+0x24=0x54). Supersedes v177, whose fix only covered the
# handler-data loss and not the ABI.
#    (old note)
# chained-IRQ API fix: irq_set_chained_handler() clears the handler data, which
# made hi6421_irq_handler() run with pmic == NULL and panic the kernel at 1.4s
# ("PC is at hi6421_irq_handler+0x8", NULL deref at 0x54, recovered from
# pstore/ramoops on the next boot).
# hws10101u v181: no system suspend. The power key has no wakeup IRQ wiring
# (the 3.18 driver only calls device_init_wakeup, and its IRQs sit behind the
# hi6421 chained domain and PL061), so s2idle suspend is a one-way trip:
# "PM: suspend entry (s2idle)" and the USB gadget disappears. During bring-up
# there is nothing to gain from suspend, so turn PM_SLEEP/SUSPEND off; screen
# off still works through the display power path.
# hws10101u v173: hardware keys. Volume up/down via k3v2_gpio_key (PL061
# gpio17 bits 1/2, delayed-work debounce); power via k3v2_power_key fed by the
# hi6421 PMIC ONKEY press/release IRQs, which requires the 3.18 hi6421 MFD
# driver with its chained irq_domain (the 5.4 mainline copy has no IRQ support).
# hws10101u v185: IPPS MCU bring-up for CPU frequency. The 32 KiB CS firmware
# (ipps/ipps-v2.bin, boardid 0x36200110) is embedded via EXTRA_FIRMWARE; the
# new mach-hisi driver enables the mcu_clk gate, patches the CPU policy bytes
# from the safe 400 MHz profile to the 1200 MHz profile, uploads the RAM image
# and starts the MCU. This is what should end the "everything is ~3x slow"
# regime caused by the A9s sitting at the bootloader clock.
# hws10101u v172: touch. The 3.18 tree's private RMI4 stack (rmi4_k3) carries
# the board power sequencing (tp-power, tp-boost), reset pulse and ATTN
# threaded-IRQ handling that the mainline stack lacks; the DT node with all
# four GPIOs is already in hi3620-hws10101u.dts.
# The out tree already carries the migrated 4.19 .config; only pin what the
# packaging path depends on (re-running this also re-checks olddefconfig).
# hws10101u v156: NET_KEY. netd's TrafficController::synchronizeKernelRCU()
# opens a PF_KEY socket (socket(AF_KEY, SOCK_RAW, PF_KEY_V2)) purely so that
# sock_release() runs synchronize_rcu() before the eBPF stats maps are swapped.
# Without CONFIG_NET_KEY the socket() fails with EAFNOSUPPORT, netd returns
# "map swap synchronize_rcu() failed" to system_server, and that
# ServiceSpecificException kills the system server at the end of boot.
"$kernel/scripts/config" --file "$out/.config" \
    --set-str INITRAMFS_SOURCE "$out/ramdisk.cpio" \
    --set-str EXTRA_FIRMWARE "ipps/ipps-v2.bin" \
    --set-str EXTRA_FIRMWARE_DIR "$kernel/firmware" \
    --enable MD --enable BLK_DEV_DM --enable EXT4_FS_SECURITY \
    --disable DEFAULT_SECURITY_DAC --enable DEFAULT_SECURITY_SELINUX \
    --enable U_SERIAL_CONSOLE --enable PSI --enable ANDROID_BINDER_IPC \
    --enable ANDROID_BINDERFS --enable ASHMEM \
    --enable BPF_SYSCALL --enable BPF_JIT --disable BPF_JIT_ALWAYS_ON \
    --enable CGROUP_BPF --enable BPF_EVENTS --enable NET_SCHED \
    --enable NET_CLS_ACT --enable NET_CLS_BPF --enable NET_ACT_BPF \
    --enable NET_SCH_INGRESS --enable MODULES --enable OVERLAY_FS \
    --enable XFRM --enable XFRM_USER --enable NET_KEY \
    --enable IP_ADVANCED_ROUTER --enable IP_MULTIPLE_TABLES \
    --enable INET_ESP --enable INET_AH \
    --enable INET_IPCOMP --enable INET_XFRM_MODE_TRANSPORT \
    --enable IPV6_MULTIPLE_TABLES --enable IPV6_ROUTER_PREF \
    --enable NETFILTER_NETLINK --enable NETFILTER_NETLINK_LOG \
    --enable NETFILTER_NETLINK_QUEUE --enable NETFILTER_NETLINK_ACCT \
    --enable NETFILTER_XT_TARGET_NFLOG --enable NETFILTER_XT_TARGET_NFQUEUE \
    --enable SECCOMP --enable SECCOMP_FILTER \
    --enable TOUCHSCREEN_RMI4 --enable RMI4K3_BUS --enable RMI4K3_I2C \
    --enable RMI4K3_GENERIC --enable RMI4K3_F11 \
    --enable KEYBOARD_K3V2_POWER --enable KEYBOARD_K3V2_GPIO \
    --disable PM_SLEEP --disable SUSPEND --enable FB_HI3620_EDC --disable FRAMEBUFFER_CONSOLE \
    --enable DRM --enable DRM_ETNAVIV --disable DRM_ETNAVIV_THERMAL \
    --disable DRM_FBDEV_EMULATION --disable DRM_FBDEV_OVERALLOC \
    --enable CMA --enable DMA_CMA --set-val CMA_SIZE_MBYTES 128 \
    --enable DEBUG_FS --enable CMA_DEBUGFS \
    --enable ZSMALLOC --enable ZRAM --enable CRYPTO_LZ4 \
    --enable SYNC_FILE --enable KERNEL_XZ --disable KERNEL_GZIP \
    --enable FB_HI3620_FBHEAP
make_args=(O="$out" ARCH=arm CROSS_COMPILE="$cross" LD="$ld")
make -C "$kernel" "${make_args[@]}" olddefconfig
for option in ARCH_HI3xxx HIGHMEM ARM_APPENDED_DTB ARM_ATAG_DTB_COMPAT \
              MMC MMC_BLOCK MMC_DW MMC_DW_K3 EFI_PARTITION \
              DRM DRM_ETNAVIV CMA DMA_CMA SYNC_FILE \
              MD BLK_DEV_DM BLK_DEV_DM_BUILTIN EXT4_FS EXT4_FS_SECURITY \
              TMPFS TMPFS_XATTR SECURITY_SELINUX DEFAULT_SECURITY_SELINUX \
              USB_DWC2 USB_DWC2_PERIPHERAL USB_G_SERIAL USB_F_ACM U_SERIAL_CONSOLE \
              ZSMALLOC ZRAM SWAP \
              PSI ANDROID_BINDER_IPC ANDROID_BINDERFS ASHMEM \
              BPF_SYSCALL BPF_JIT CGROUP_BPF NET_SCHED NET_CLS_ACT \
              NET_CLS_BPF NET_ACT_BPF NET_SCH_INGRESS \
              SECCOMP SECCOMP_FILTER; do
    grep -qx "CONFIG_${option}=y" "$out/.config" || { printf 'Missing CONFIG_%s=y\n' "$option" >&2; exit 1; }
done
grep -qx 'CONFIG_DEFAULT_SECURITY_SELINUX=y' "$out/.config"
grep -q '^CONFIG_LSM=.*selinux' "$out/.config"
grep -Fxq "CONFIG_INITRAMFS_SOURCE=\"$out/ramdisk.cpio\"" "$out/.config"
rm -f "$out/usr/initramfs_data.cpio" "$out/usr/initramfs_data.cpio.gz" \
      "$out/usr/initramfs_data.o" "$out/usr/built-in.a"
make -C "$kernel" "${make_args[@]}" -j"${JOBS:-8}" zImage hi3620-hws10101u.dtb

boot=$out/arch/arm/boot
zimage=$boot/zImage
dtb=$boot/dts/hi3620-hws10101u.dtb
python3 -I "$kbuild/los18-firststage-ramdisk.py" verify "$out/ramdisk.cpio" "$init" \
    "$out/usr/initramfs_data.cpio.gz" "$boot/compressed/piggy_data" "$zimage"

# Use the verified v17 header as template. Pack locally and publish only after byte checks.
python3 -I - "$v17" "$zimage" "$dtb" "$out" "$image" "$kbuild/pack-419-boot.py" <<'PY'
from hashlib import sha256
from pathlib import Path
import struct
import subprocess
import sys

v17, zimage, dtb, out, destination, packer = map(Path, sys.argv[1:])
base = v17.read_bytes()
assert sha256(base).hexdigest() == '6e19f4c899cc2e5de17e3812576dd6a57708292ccb9717be6854f8c75281cfbe'
assert base[:8] == b'ANDROID!'
assert struct.unpack_from('<8I', base, 12) == (0x8000, 0, 0x1000000, 0, 0xf00000, 0x100, 2048, 0)
cmdline = base[64:576].split(b'\0', 1)[0].decode('ascii')
# v119: quiet console + no idle=poll + audit off.
#  * console=ttyGS0 and the relay both push every record to the same UART, and
#    idle=poll keeps all four cores spinning, so the SoC throttles and boot
#    crawls. The relay alone forwards the complete kmsg ring.
#  * permissive SELinux logs thousands of avc denials per second; audit=0 stops
#    that CPU and logd churn while the policy is still being written.
tokens = [t for t in cmdline.split()
          if not t.startswith('console=ttyGS0')
          and t not in ('maxcpus=1', 'k3lastlog', 'idle=poll', 'audit=0')]
tokens = ['loglevel=4' if t == 'loglevel=7' else t for t in tokens]
tokens.append('audit=0')
cmdline = ' '.join(tokens)
cmdline += " k3pid1watch androidboot.selinux=permissive audit=0"
assert len(cmdline.encode()) < 512
z, d = zimage.read_bytes(), dtb.read_bytes()
magic, start, end = struct.unpack_from('<III', z, 0x24)
assert magic == 0x016f2818 and end - start == len(z) and len(z) % 8 == 0
assert struct.unpack_from('>II', d) == (0xd00dfeed, len(d))
packed_size = 2048 + ((len(z) + len(d) + 2047) // 2048) * 2048
assert packed_size <= 8 * 1024 * 1024, 'boot image exceeds p11'
local = out / destination.name
subprocess.run([sys.executable, '-I', str(packer), str(v17), str(zimage), str(dtb),
                str(local), cmdline], check=True)
blob = local.read_bytes()
assert len(blob) == packed_size
assert struct.unpack_from('<I', blob, 8)[0] == len(z) + len(d)
cmd = cmdline.encode()
assert blob[:8] == base[:8] and blob[12:64] == base[12:64]
assert blob[64:64 + len(cmd)] == cmd and not any(blob[64 + len(cmd):576])
assert blob[576:2048] == base[576:2048]
assert blob[2048:2048 + len(z)] == z
assert blob[2048 + len(z):2048 + len(z) + len(d)] == d
assert not any(blob[2048 + len(z) + len(d):])
with destination.open('xb') as f:
    f.write(blob)
assert destination.read_bytes() == blob
print(f'VERIFIED {len(blob)} bytes, SHA-256 {sha256(blob).hexdigest()}  {destination.name}')
PY
