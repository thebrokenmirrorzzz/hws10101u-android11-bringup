from pathlib import Path

src = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v322.sh')
s = src.read_text()
s = s.replace('boot-ack54-los18-v322.img', 'boot-ack54-los18-v328.img', 1)

anchor = '''# hws10101u: install the patched etnaviv driver into the overlay upper.
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null
exec 1>/dev/kmsg 2>&1
'''
add = anchor + '''
# hws10101u v328: A/B test the HWC overlay path.  The GEM refcount underflow
# and the following oops appear right after the new nav-bar/keyguard
# composition.  With this file present hwcomposer.default.so keeps
# overlay_on=0, i.e. SurfaceFlinger client-composes every frame.  If the
# freeze disappears, the overlay path is the trigger; if not, look at the
# launcher/app-widget side.
mkdir -p /data/local/tmp
touch /data/local/tmp/hwc_no_overlay
echo "<hwsgpu: hwc_no_overlay set>"
'''
assert anchor in s, 'gpu-fix anchor missing'
s = s.replace(anchor, add, 1)

dst = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v328.sh')
dst.write_text(s)
dst.chmod(0o755)
print('wrote', dst)
