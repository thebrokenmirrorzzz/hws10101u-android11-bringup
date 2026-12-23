#
# Huawei MediaPad 10 FHD (S10-101u / hws10101u)
# HiSilicon K3V2 (Cortex-A9 x4), Vivante GC4000
#
# Android 11 (LineageOS 18.1) bring-up skeleton.
# 3.18.140 prebuilt (zImage + appended DTB); Android 11 supplies the ramdisk.
#

DEVICE_PATH := device/huawei/hws10101u

# ---------------- 平台 ----------------
TARGET_BOARD_PLATFORM := k3v2
TARGET_BOOTLOADER_BOARD_NAME := hws10101u
TARGET_BOARD_PLATFORM_GPU := gc4000

# ---------------- CPU / ABI ----------------
TARGET_ARCH := arm
TARGET_ARCH_VARIANT := armv7-a-neon
TARGET_CPU_VARIANT := cortex-a9
TARGET_CPU_ABI := armeabi-v7a
TARGET_CPU_ABI2 := armeabi
TARGET_CPU_SMP := true
TARGET_USES_64_BIT_BINDER := false
TARGET_SUPPORTS_64_BIT_APPS := false

# ---------------- 引导 / 内核 ----------------
TARGET_NO_BOOTLOADER := true
TARGET_NO_RADIOIMAGE := true

# prebuilt/kernel = 3.18 zImage 后接 hi3620-hws10101u.dtb
TARGET_PREBUILT_KERNEL := $(DEVICE_PATH)/prebuilt/kernel
BOARD_KERNEL_PAGESIZE := 2048
BOARD_KERNEL_BASE := 0x00000000
BOARD_KERNEL_CMDLINE := console=tty0 loglevel=4 panic=0 consoleblank=0 idle=poll clk_ignore_unused mem=768M vmalloc=512M androidboot.hardware=hws10101u androidboot.selinux=permissive
BOARD_MKBOOTIMG_ARGS := --kernel_offset 0x00008000 --ramdisk_offset 0x01000000 --second_offset 0x00f00000 --tags_offset 0x00000100

# ---------------- 分区 ----------------
# 实机: p10 recovery 16 MiB / p11 boot 8 MiB / p15 cache 256 MiB /
#       p16 system 2 GiB / p22 data ~11.85 GiB。
# system.img 展开后固定 1536 MiB，留在扩容后的 p16 范围内。
BOARD_BOOTIMAGE_PARTITION_SIZE := 8388608
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 1610612736
BOARD_CACHEIMAGE_PARTITION_SIZE := 268435456
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 16777216
BOARD_FLASH_BLOCK_SIZE := 4096

TARGET_USERIMAGES_USE_EXT4 := true
BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4

# ---------------- 显示 ----------------
TARGET_SCREEN_WIDTH := 1920
TARGET_SCREEN_HEIGHT := 1200

# ---------------- 单 system 镜像 ----------------
# 这块板子没有独立 vendor 分区，vendor 内容放 system/vendor。
TARGET_COPY_OUT_VENDOR := system/vendor
BOARD_USES_VENDORIMAGE := false
DEVICE_MANIFEST_FILE := $(DEVICE_PATH)/manifest.xml

# ---------------- recovery / OTA ----------------
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/recovery.fstab
TARGET_OTA_ASSERT_DEVICE := hws10101u,s10-101u

# ---------------- 其它 ----------------
BOARD_HAVE_BLUETOOTH := false
BOARD_AVB_ENABLE := false
TARGET_USES_ION := false

# ---------------- GPU (etnaviv / GC4000) ----------------
# 主线 etnaviv DRM 驱动已在 5.4 内核里绑定成功（model 0x4000 rev 0x5222）。
# 打开后就构建 Mesa 的 gallium etnaviv 驱动：
#   libGLES_mesa.so（EGL+GLES，含 platform_surfaceless/android）
#   gallium_dri.so（静态链 libetnaviv_drm）
# 先只用于离屏（surfaceless）验证；gralloc_drm/HWC 另一步。
BOARD_GPU_DRIVERS := etnaviv
