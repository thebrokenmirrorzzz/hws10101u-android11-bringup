#
# hws10101u 设备配置（Android 11 骨架）
#
# 第一阶段只保证 AOSP/Lineage 系统能完整编译出 system.img / boot.img。
# 原厂 32 位 HAL（gralloc/HWC/音频等）还没有 18.1 版本，暂不打包。
#

DEVICE_PATH := device/huawei/hws10101u

$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/languages_full.mk)

PRODUCT_CHARACTERISTICS := tablet

# hws10101u: 静态 overlay（frameworks/base/core/res）。
# 目前只覆盖 config_showNavigationBar=true —— 设备没有实体 Home/Back 键，
# 必须显示屏幕内导航栏，手势导航选择才有意义。
PRODUCT_PACKAGE_OVERLAYS += $(DEVICE_PATH)/overlay
PRODUCT_AAPT_CONFIG := normal hdpi
PRODUCT_AAPT_PREF_CONFIG := hdpi

# ---------------- system root ----------------
# Android 11 init / ueventd 从根路径读 /init.<hw>.rc、/ueventd.<hw>.rc。
# system-as-root 构建中 "root/" 目标即镜像根，运行期就是 "/"，这是唯一
# 正确的位置（放 /system/... 或 ramdisk 都读不到）。
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/rootdir/fstab.hws10101u:$(TARGET_COPY_OUT_RAMDISK)/fstab.hws10101u \
    $(DEVICE_PATH)/rootdir/init.hws10101u.rc:root/init.hws10101u.rc \
    $(DEVICE_PATH)/rootdir/ueventd.hws10101u.rc:root/ueventd.hws10101u.rc \

# hws10101u: 平板/桌面必备的 system feature。PRODUCT_CHARACTERISTICS := tablet
# 只设置 ro.build.characteristics，并不会把 feature XML 打进镜像。缺了
# android.software.app_widgets，SystemServer 就不启动 AppWidgetService，
# AppWidgetManager.getInstance() 返回 null，Trebuchet 在 WidgetManagerHelper
# 里 NPE 循环（"Trebuchet 屡次停止运行"）。
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.software.app_widgets.xml:$(TARGET_COPY_OUT_SYSTEM)/etc/permissions/android.software.app_widgets.xml

# ---------------- 属性 ----------------
PRODUCT_PROPERTY_OVERRIDES += \
    ro.sf.lcd_density=240 \
    ro.opengles.version=131072 \
    wifi.interface=wlan0 \
    persist.sys.usb.config=adb

# ---------------- 低内存（Android Go）配置 ----------------
# 板载 1 GB DRAM，但 bootloader 的 cmdline 是 mem=768M，内核实际可用 768 MB。
# 768 MB 上按 2 GB 设备的内存策略配置，system_server 和 SystemUI 会互相挤死，
# 现象就是反复的 "SystemUI 无响应" 与应用崩溃。这里对齐 Android Go 的策略：
#   * ro.config.low_ram      ActivityManager 按低内存设备裁剪缓存与后台进程
#   * speed-profile 预编译   system_server/服务常驻 odex 更小，省 RAM
#   * boot image 用 profile  只 AOT 编译热点路径，减少无用常驻代码
#   * HWUI 缓存下调          每个应用少占十几 MB 图形内存（大面板尤其明显）
# 压缩交换由内核 CONFIG_ZRAM 提供（320 MB / lz4），运行期由
# /system/bin/hws-zram.sh 配置并 swapon。
PRODUCT_PROPERTY_OVERRIDES += \
    ro.config.low_ram=true \
    ro.config.zram=true \
    ro.hwui.texture_cache_size=24 \
    ro.hwui.layer_cache_size=8 \
    ro.hwui.path_cache_size=4 \
    ro.hwui.gradient_cache_size=0.5 \
    ro.hwui.r_buffer_cache_size=4 \
    ro.hwui.drop_shadow_cache_size=2

# 2026-12-01: the first low-RAM image also carried
#   PRODUCT_SYSTEM_SERVER_COMPILER_FILTER := speed-profile
#   PRODUCT_USE_PROFILE_FOR_BOOT_IMAGE := true
#   PRODUCT_DEX_PREOPT_BOOT_IMAGE_PROFILE_LOCATION := ...
#   PRODUCT_ART_TARGET_INCLUDE_DEBUG_BUILD := false
#   PRODUCT_MINIMIZE_JAVA_DEBUG_INFO := true
# and that image booted to the animation and stopped: zygote came up, but
# system_server never started again after a restart (no SystemServer log at all
# past 230 s), leaving the device looping on the boot animation.  Those five are
# all dexopt/boot-image changes, so they are withdrawn; the runtime properties
# above are what actually implement the low-RAM policy.

# 开发期 adbd 直接 root（刷机/取证需要）
PRODUCT_DEFAULT_PROPERTY_OVERRIDES += \
    ro.secure=0 \
    ro.adb.secure=0

# This is a pre-Treble device; the stock Android 4.1.2 firmware reports API 16.
# This records the device generation, not the Android 11 platform API (30).
PRODUCT_SHIPPING_API_LEVEL := 16
