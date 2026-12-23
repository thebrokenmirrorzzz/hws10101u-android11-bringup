#!/usr/bin/env python3
"""Build and verify the embedded newc archive for the p16-only diagnostic."""
import gzip
import lzma
import os
import stat
import struct
import sys
from pathlib import Path

MARKER = b'hws10101u-p16-ro-v20'
BASE_MARKER = b'hws10101u-early-boot'
DIAGNOSTIC_TEXT = b'hws10101u-p16-ro: switched root to read-only p16'


def decompress_kernel(blob):
    """The kernel image may be gzip or xz compressed (v231 switched to XZ).

    5.4's cmd_xzkern appends the uncompressed size as 4 raw bytes right after
    the XZ stream, so the blob always carries trailing non-stream data.  A
    plain lzma.decompress() tries to read that as another concatenated stream
    and reports "Compressed data ended before the end-of-stream marker" even
    for a perfectly good kernel.  LZMADecompressor stops at the end of the
    first stream, which is what we want.
    """
    if blob[:6] == b'\xfd7zXZ\x00':
        d = lzma.LZMADecompressor()
        out = d.decompress(blob)
        if not d.eof:
            # cmd_xzkern masks a killed xz behind size_append, so a truncated
            # stream can reach this point: refuse it instead of packing it.
            raise ValueError('kernel XZ stream is truncated')
        return out
    return gzip.decompress(blob)


def align4(offset):
    return (offset + 3) & ~3


def records(archive):
    pos = 0
    names = set()
    while pos + 110 <= len(archive):
        start = pos
        header = archive[pos:pos + 110]
        if header[:6] != b'070701':
            raise ValueError(f'invalid newc magic at {pos}')
        fields = [int(header[i:i + 8], 16) for i in range(6, 110, 8)]
        namesize = fields[11]
        pos += 110
        name = archive[pos:pos + namesize]
        if not name or name[-1:] != b'\0' or name[:-1] in names:
            raise ValueError(f'invalid or duplicate entry: {name!r}')
        name = name[:-1]
        names.add(name)
        data_start = align4(pos + namesize)
        end = data_start + fields[6]
        pos = align4(end)
        if pos > len(archive):
            raise ValueError(f'truncated entry: {name!r}')
        yield name, start, pos, header, archive[data_start:end]
        if name == b'TRAILER!!!':
            if any(archive[pos:]):
                raise ValueError('unexpected data after newc trailer')
            return
    raise ValueError('newc trailer missing')


def check_init(init):
    if init[:6] != b'\x7fELF\x01\x01' or struct.unpack_from('<H', init, 18)[0] != 40:
        raise ValueError('first-stage init is not an ARM ELF32 binary')
    phoff = struct.unpack_from('<I', init, 28)[0]
    entsize, count = struct.unpack_from('<HH', init, 42)
    if not count or entsize < 32 or phoff + count * entsize > len(init):
        raise ValueError('invalid program headers in first-stage init')
    if any(struct.unpack_from('<I', init, phoff + i * entsize)[0] == 3 for i in range(count)):
        raise ValueError('first-stage init must not require an ELF interpreter')
    if DIAGNOSTIC_TEXT not in init:
        raise ValueError('first-stage init was built without the p16-only diagnostic')


def payload_records(directory, ino_start=1000):
    """Serialize a host directory tree as extra newc entries under hws_payload/.

    The kernel's initramfs unpacker does NOT create missing parent directories,
    so the top-level 'hws_payload' entry itself has to be in the archive. v120
    and v121 shipped payloads without it: every child entry failed with ENOENT
    and /hws_payload never existed at runtime, silently killing the whole
    ramdisk payload channel.
    """
    directory = Path(directory)
    out = bytearray()
    ino = ino_start

    def emit(name, mode, data, nlink):
        nonlocal ino
        fields = (ino, mode, 0, 0, nlink, 0, len(data), 0, 0, 0, 0,
                  len(name) + 1, 0)
        out.extend(b'070701' + b''.join(f'{n:08x}'.encode() for n in fields))
        out.extend(name + b'\0')
        out.extend(bytes(-len(out) % 4))
        out.extend(data + bytes(-len(data) % 4))
        ino += 1

    emit(b'hws_payload', 0o040755, b'', 2)
    for path in sorted(directory.rglob('*')):
        rel = path.relative_to(directory)
        name = b'hws_payload/' + str(rel).encode()
        info = path.lstat()
        if path.is_symlink():
            emit(name, 0o120777, os.readlink(path).encode(), 1)
        elif path.is_dir():
            emit(name, 0o040755, b'', 2)
        else:
            mode = 0o100755 if info.st_mode & 0o111 else 0o100644
            emit(name, mode, path.read_bytes(), 1)
    return bytes(out)


def create(base, compressed, old_piggy, old_boot, init_file, output, payload=None):
    archive = base.read_bytes()
    compressed = compressed.read_bytes()
    piggy = old_piggy.read_bytes()
    if (gzip.decompress(compressed) != archive or compressed not in decompress_kernel(piggy)
            or piggy not in old_boot.read_bytes()):
        raise ValueError('archive does not match the known LOS 18.1 v21 boot image')
    entries = {record[0]: record for record in records(archive)}
    if not {b'init', b'fstab.hws10101u', BASE_MARKER} <= entries.keys() or MARKER in entries:
        raise ValueError('unexpected v21 ramdisk entries')
    init = init_file.read_bytes()
    check_init(init)
    _, start, end, header, _ = entries[b'init']
    mode = int(header[14:22], 16)
    if not stat.S_ISREG(mode) or not mode & 0o111:
        raise ValueError('v21 init entry is not executable')
    prefix = header[:54] + f'{len(init):08x}'.encode() + header[62:] + b'init\0'
    replacement = prefix + bytes(-len(prefix) % 4) + init + bytes(-len(init) % 4)
    marker_fields = (0, 0o100400, 0, 0, 1, 0, 0, 0, 0, 0, 0, len(MARKER) + 1, 0)
    marker = b'070701' + b''.join(f'{n:08x}'.encode() for n in marker_fields) + MARKER + b'\0'
    marker += bytes(-len(marker) % 4)
    extra = b''
    if payload is not None:
        extra = payload_records(payload)
    trailer = entries[b'TRAILER!!!'][1]
    result = (archive[:start] + replacement + archive[end:trailer] + marker + extra +
              archive[trailer:])
    verify_archive(result, init)
    output.write_bytes(result)
    print(f'Verified v21 provenance and created diagnostic archive: {len(result)} bytes'
          f' (payload {len(extra)} bytes)')


def verify_archive(archive, init):
    entries = {record[0]: record for record in records(archive)}
    check_init(init)
    if not {b'init', b'fstab.hws10101u', BASE_MARKER, MARKER} <= entries.keys():
        raise ValueError('required diagnostic ramdisk entries missing')
    if (entries[b'init'][4] != init or entries[MARKER][4] or
            b'bin/devmem' in entries or b'sbin/android-init' in entries or
            b'system/bin/recovery' in entries):
        raise ValueError('wrong init, invalid marker, or incompatible ramdisk')


def main():
    action, *paths = sys.argv[1:]
    paths = list(map(Path, paths))
    if action == 'create':
        create(*paths)
    elif action == 'verify':
        archive, init, compressed, piggy, zimage = (p.read_bytes() for p in paths)
        verify_archive(archive, init)
        if gzip.decompress(compressed) != archive or compressed not in decompress_kernel(piggy):
            raise ValueError('built kernel did not embed the intended initramfs')
        if piggy not in zimage:
            raise ValueError('verified compressed kernel not present in final zImage')
        print('Embedded first-stage ARM init and diagnostic marker verified')
    else:
        raise ValueError(f'unknown action: {action}')


if __name__ == '__main__':
    main()
