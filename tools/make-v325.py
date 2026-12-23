from pathlib import Path

# 1) Device tree: declare the tablet system feature so future system images
#    contain it.  PRODUCT_CHARACTERISTICS := tablet only sets
#    ro.build.characteristics; it does not copy any feature XML.
mk = Path('/home/thebrokenmirror/lineage18.1/device/huawei/hws10101u/device.mk')
s = mk.read_text()
anchor = """PRODUCT_COPY_FILES += \\
    $(DEVICE_PATH)/rootdir/fstab.hws10101u:$(TARGET_COPY_OUT_RAMDISK)/fstab.hws10101u \\
    $(DEVICE_PATH)/rootdir/init.hws10101u.rc:root/init.hws10101u.rc \\
    $(DEVICE_PATH)/rootdir/ueventd.hws10101u.rc:root/ueventd.hws10101u.rc \\
"""
add = anchor + """
# hws10101u: 平板/桌面必备的 system feature。PRODUCT_CHARACTERISTICS := tablet
# 只设置 ro.build.characteristics，并不会把 feature XML 打进镜像。缺了
# android.software.app_widgets，SystemServer 就不启动 AppWidgetService，
# AppWidgetManager.getInstance() 返回 null，Trebuchet 在 WidgetManagerHelper
# 里 NPE 循环（"Trebuchet 屡次停止运行"）。
PRODUCT_COPY_FILES += \\
    frameworks/native/data/etc/android.software.app_widgets.xml:$(TARGET_COPY_OUT_SYSTEM)/etc/permissions/android.software.app_widgets.xml
"""
assert anchor in s, 'device.mk anchor missing'
s = s.replace(anchor, add, 1)
mk.write_text(s)
print('patched', mk)

# 2) v325 boot image: deliver the same XML through the overlay payload so the
#    fix lands without a 15-minute p16 flash.
src = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v322.sh')
t = src.read_text()
t = t.replace('boot-ack54-los18-v322.img', 'boot-ack54-los18-v325.img', 1)

anchor2 = '# hws10101u v298: compressed swap + low-RAM profile.'
add2 = '''# hws10101u v325: deliver the app_widgets feature XML through the overlay
# payload instead of waiting for the next system-image flash.  Without it
# SystemServer never starts AppWidgetService, AppWidgetManager.getInstance()
# returns null and Trebuchet crash-loops in WidgetManagerHelper.getAllProviders().
mkdir -p "$payload/system/etc/permissions"
cp /home/thebrokenmirror/lineage18.1/frameworks/native/data/etc/android.software.app_widgets.xml \\
   "$payload/system/etc/permissions/"

''' + anchor2
assert anchor2 in t, 'build script anchor missing'
t = t.replace(anchor2, add2, 1)

dst = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v325.sh')
dst.write_text(t)
dst.chmod(0o755)
print('wrote', dst)
