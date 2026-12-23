from pathlib import Path

dev = Path('/home/thebrokenmirror/lineage18.1/device/huawei/hws10101u')
overlay = dev / 'overlay/frameworks/base/core/res/res/values/config.xml'
overlay.parent.mkdir(parents=True, exist_ok=True)

if (not overlay.exists()) or ('config_showNavigationBar' not in overlay.read_text()):
    overlay.write_text('''<?xml version="1.0" encoding="utf-8"?>
<!--
  hws10101u 2026-12-03: 这台平板没有可用的实体 Home/Back 键，但 AOSP 的
  framework 默认 config_showNavigationBar=false（把导航交给实体键）。
  打开后 WindowManager 显示屏幕内导航栏（默认三键），Settings 里的
  "System navigation"（三键/手势）也随之出现。
-->
<resources>
    <bool name="config_showNavigationBar">true</bool>
</resources>
''')
    print('wrote', overlay)

mk = dev / 'device.mk'
s = mk.read_text()
if 'PRODUCT_PACKAGE_OVERLAYS' not in s:
    anchor = 'PRODUCT_CHARACTERISTICS := tablet\n'
    assert anchor in s, 'device.mk characteristics anchor missing'
    s = s.replace(anchor, anchor + '''
# hws10101u: 静态 overlay（frameworks/base/core/res）。
# 目前只覆盖 config_showNavigationBar=true —— 设备没有实体 Home/Back 键，
# 必须显示屏幕内导航栏，手势导航选择才有意义。
PRODUCT_PACKAGE_OVERLAYS += $(DEVICE_PATH)/overlay
''', 1)
    mk.write_text(s)
    print('patched', mk)
else:
    print('device.mk already has PRODUCT_PACKAGE_OVERLAYS')
