from pathlib import Path

src = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v321.sh')
s = src.read_text()
s = s.replace('boot-ack54-los18-v321.img', 'boot-ack54-los18-v322.img', 1)

anchor = '''# hws10101u: install the patched etnaviv driver into the overlay upper.
echo on > /proc/sys/kernel/printk_devkmsg 2>/dev/null
exec 1>/dev/kmsg 2>&1
'''
add = anchor + '''# hws10101u v322: the Nov-28 cache payload carries a 766-byte /system/bin/logcat
# wrapper that ignores its arguments, so every tool that calls logcat gets the
# same fixed dump (this is why the v297 crash probe never reached its memory
# line).  Delete the overlay copy; the image's real logcat in the lower layer
# becomes visible again.  logcat.real stays because the probes call it directly.
rm -f /system/bin/logcat
'''
assert anchor in s, 'gpu-fix anchor missing'
s = s.replace(anchor, add, 1)

# hws-sui-probe.sh is copied from $kbuild, so the v322 probe text is picked up
# by updating /home/thebrokenmirror/kbuild/hws-sui-probe.sh (done separately).

dst = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v322.sh')
dst.write_text(s)
dst.chmod(0o755)
print('wrote', dst)
