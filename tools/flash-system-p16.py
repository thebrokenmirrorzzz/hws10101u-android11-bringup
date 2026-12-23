"""Push the 1 GiB system image to p16 through recovery adb, verifying each chunk.

Why not `adb shell dd < image`: the old adbd allocates a PTY, the line
discipline mangles the binary stream (it echoed the image back to the
terminal).  Pushing to /tmp is binary-safe; /tmp is a 424 MB tmpfs, so the
image goes in 100 MiB pieces and each piece is read back and compared before
the next one is pushed.

Sizes are padded to 4096 so every dd uses whole blocks; the padding lands in
unused partition space right after the filesystem.
"""
import hashlib
import os
import subprocess
import sys

SRC = r"\\wsl.localhost\Ubuntu-20.04\home\brokenmirror\lineage18.1\out\target\product\hws10101u\system.img"
ADB = r"D:\platform-tool\adb.exe"
TMP = r"C:\Users\guduy\AppData\Local\Temp\hws-sysflash"
DEV = "/dev/block/mmcblk0p16"
BLK = 4096
CHUNK = 100 * 1024 * 1024

os.makedirs(TMP, exist_ok=True)
local_chunk = os.path.join(TMP, "chunk.bin")
size = os.path.getsize(SRC)
pad = (-size) % BLK
total = size + pad
nchunks = (total + CHUNK - 1) // CHUNK
print(f"image={size} pad={pad} total={total} chunks={nchunks}", flush=True)


def run(argv, timeout=600):
    p = subprocess.run(argv, capture_output=True, timeout=timeout)
    out = p.stdout.decode("utf-8", "replace") + p.stderr.decode("utf-8", "replace")
    if p.returncode != 0:
        raise RuntimeError(f"{argv} failed rc={p.returncode}: {out[:400]}")
    return out


def device_md5(skip_blocks, count_blocks):
    out = run([ADB, "shell",
               f"dd if={DEV} bs={BLK} skip={skip_blocks} count={count_blocks} | md5sum"],
              timeout=900)
    return out.split()[0]


with open(SRC, "rb") as f:
    for i in range(nchunks):
        want = min(CHUNK, total - i * CHUNK)
        data = f.read(want)
        if len(data) < want:                       # last chunk: zero pad
            data += b"\x00" * (want - len(data))
        md5 = hashlib.md5(data).hexdigest()
        with open(local_chunk, "wb") as c:
            c.write(data)
        run([ADB, "push", local_chunk, "/tmp/c.bin"], timeout=900)
        blocks = want // BLK
        seek = i * (CHUNK // BLK)
        run([ADB, "shell",
             f"dd if=/tmp/c.bin of={DEV} bs={BLK} seek={seek} conv=notrunc; sync; "
             f"rm -f /tmp/c.bin"],
            timeout=900)
        got = device_md5(seek, blocks)
        ok = (got == md5)
        print(f"chunk {i+1}/{nchunks} off={seek*BLK} bytes={want} "
              f"want={md5[:12]} got={got[:12]} {'OK' if ok else 'MISMATCH'}", flush=True)
        if not ok:
            sys.exit(f"chunk {i+1} verify failed")

print("all chunks verified; doing a full read-back", flush=True)

# Read the whole padded range back in 1 MiB blocks.  dd can only cover whole
# blocks, so hash exactly the same prefix locally and compare that.
n_mib = total // (1024 * 1024)
h = hashlib.md5()
left = n_mib * 1024 * 1024
with open(SRC, "rb") as f:
    while left:
        block = f.read(min(8 * 1024 * 1024, left))
        if not block:
            block = b"\x00" * min(8 * 1024 * 1024, left)
        h.update(block)
        left -= len(block)
print(f"local md5 over {n_mib} MiB = {h.hexdigest()}", flush=True)

out = run([ADB, "shell", f"dd if={DEV} bs=1M count={n_mib} | md5sum"], timeout=1800)
got = out.split()[0]
print(f"device md5 over {n_mib} MiB = {got}", flush=True)
print("FULL READBACK OK" if got == h.hexdigest() else "FULL READBACK MISMATCH", flush=True)
