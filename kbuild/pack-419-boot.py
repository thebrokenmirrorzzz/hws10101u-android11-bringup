#!/usr/bin/env python3
"""Pack the 4.19 first-boot image: appended-DTB kernel, no external ramdisk."""
import struct
import sys
from pathlib import Path

base, zimage, dtb, out, cmdline = (Path(sys.argv[1]), Path(sys.argv[2]),
                                   Path(sys.argv[3]), Path(sys.argv[4]), sys.argv[5])
data = base.read_bytes()
assert data[:8] == b'ANDROID!', 'base is not an android boot image'
magic, ksize, kaddr, rsize, raddr, ssize, saddr, tags, page, hver = struct.unpack(
    '<8sIIIIIIIII', data[:44])
print('base header:', ksize, rsize, page)

kernel = zimage.read_bytes() + bytes(-len(zimage.read_bytes()) % 8) + dtb.read_bytes()
cmd = cmdline.encode()
assert len(cmd) < 512

hdr = bytearray(data[:page])
struct.pack_into('<I', hdr, 8, len(kernel))          # kernel_size
struct.pack_into('<I', hdr, 16, 0)                   # ramdisk_size = none
struct.pack_into('<I', hdr, 24, 0)                   # second_size
hdr[64:64 + 512] = cmd + b'\x00' * (512 - len(cmd))

# Keep the as-installed load addresses; mkbootimg zeroes them without a ramdisk.
if (raddr, saddr) == (0, 0):
    struct.pack_into('<2I', hdr, 20, 0x01000000)
    struct.pack_into('<I', hdr, 28, 0x00f00000)

def pad(b):
    r = len(b) % page
    return b + (b'\x00' * (page - r) if r else b'')

blob = bytes(hdr) + pad(kernel)
# 版本漂移护栏：目标文件已存在且内容不同时拒绝静默覆盖
# （v3/v5/v11 三次被新内容覆盖的教训）。
if out.exists() and out.read_bytes() != blob:
    import hashlib as _h
    raise SystemExit(
        f'REFUSED: {out} exists with different content '
        f'(old {_h.sha256(out.read_bytes()).hexdigest()[:12]}, '
        f'new {_h.sha256(blob).hexdigest()[:12]}) — bump the version in pack-419-run.sh')
out.write_bytes(blob)
import hashlib
print('wrote', out, len(blob), 'bytes sha256', hashlib.sha256(blob).hexdigest())
assert len(blob) <= 8388608, 'exceeds p11 capacity'
