#
# lineage_hws10101u 产品定义
#

$(call inherit-product, device/huawei/hws10101u/device.mk)
$(call inherit-product, vendor/lineage/config/common_full_tablet_wifionly.mk)

PRODUCT_NAME := lineage_hws10101u
PRODUCT_DEVICE := hws10101u
PRODUCT_BRAND := Huawei
PRODUCT_MODEL := MediaPad 10 FHD
PRODUCT_MANUFACTURER := HUAWEI

# Mesa (external/mesa3d) is built through its Android.mk, which requires the
# path to be a Soong namespace when BOARD_GPU_DRIVERS is set.
PRODUCT_SOONG_NAMESPACES += external/mesa3d

# hws10101u 2026-12-02: the rebuilt system image started shipping the example
# audio, lights and keymaster HAL services that the payload already provides -
# and the payload's are the only ones that work on this board (lights needs
# user system, keystore looks for keymaster @3.0).  With both present the two
# copies race to register the same interface, the loser calls LOG(FATAL), and
# audioserver is left without an IDevicesFactory: it SIGSEGVs inside
# AudioFlinger::AudioFlinger(), and the tombstone storm starves system_server's
# main thread until the watchdog kills it, so the boot never completes.  The
# Nov-14 system image that worked contained none of these packages; filter them
# out to get back to that arrangement.
PRODUCT_PACKAGES := $(filter-out \
    android.hardware.audio.service \
    android.hardware.lights-service.example \
    android.hardware.keymaster@4.0-service, \
    $(PRODUCT_PACKAGES))
