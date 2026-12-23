"""Decode a base64 block that the on-device probe wrote to /dev/kmsg.

The capture file interleaves kmsg records; each line looks like
"<pri>,<seq>,<ts>,-;<payload>".  The probe brackets its base64 with
"<hwsdb: size=N base64 below>" and "<hwsdb: base64 end>".
"""
import base64
import sys

path = sys.argv[1]
want = int(sys.argv[2]) if len(sys.argv) > 2 else 1

blocks = []
cur = None
for raw in open(path, "rb"):
    line = raw.decode("utf-8", "replace").rstrip("\r\n")
    if ",-;" in line:
        line = line.split(",-;", 1)[1]
    elif line.startswith("<hwsdb") or line.startswith("<hwsanr2"):
        pass
    if "base64 below" in line:
        cur = []
        continue
    if "base64 end" in line:
        if cur is not None:
            blocks.append("".join(cur))
        cur = None
        continue
    if cur is not None:
        s = line.strip()
        # keep only the base64 alphabet, kmsg may interleave other records
        if s and all(c.isalnum() or c in "+/=" for c in s):
            cur.append(s)

if not blocks:
    print("no base64 block found")
    sys.exit(1)

data = base64.b64decode(blocks[min(want, len(blocks)) - 1] + "===")
sys.stdout.buffer.write(data)
