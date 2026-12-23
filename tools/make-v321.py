from pathlib import Path

src = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v320.sh')
s = src.read_text()
s = s.replace('boot-ack54-los18-v320.img', 'boot-ack54-los18-v321.img', 1)

anchor = '# hws10101u v298: compressed swap + low-RAM profile.'
add = '''# hws10101u v321: capture the SystemUI native crash.  v297's crash probe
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

''' + anchor
assert anchor in s, 'anchor missing'
s = s.replace(anchor, add, 1)

dst = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v321.sh')
dst.write_text(s)
dst.chmod(0o755)
print('wrote', dst)
