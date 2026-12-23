#!/usr/bin/env bash
# Pack the Android 11 ramdisk into a separate 3.18 diagnostic boot image.
set -euo pipefail

if (( $# != 2 && $# != 3 )) || [[ $# == 3 && $3 != --pack-only ]]; then
    printf 'Usage: %s KBUILD_DIRECTORY OUTPUT_DIRECTORY [--pack-only]\n' "$0" >&2
    exit 2
fi

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../../.."
android=$PWD
kbuild=$(realpath -- "$1")
output=$(realpath -m -- "$2")
product=$android/out/target/product/hws10101u
host_bin=$android/out/host/linux-x86/bin
baseline=$kbuild/out318-lineage18
kernel=$kbuild/k318
cross=$kbuild/arm-eabi-4.8-master/bin/arm-eabi-
jobs=${JOBS:-3}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || exit 2
[[ $output != *[[:space:]]* ]] || exit 2
if (( $# == 2 )); then
    mkdir -p -- "$output"
    export LD_LIBRARY_PATH=$kbuild/hostlibs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
    build_kernel=1
else
    build_kernel=0
fi

if (( build_kernel )); then
if [[ -n ${INITRAMFS_DIR:-} ]]; then
    cpio_source=$(realpath -- "$INITRAMFS_DIR")
    [[ -d $cpio_source && -x $cpio_source/init ]]
else
# Append an empty opt-in file before the archive trailer without changing Android's file metadata.
python3 -I - "$product/ramdisk.img" "$output/ramdisk.cpio" <<'PY'
from pathlib import Path
import gzip
import sys

source, output = map(Path, sys.argv[1:])
archive = gzip.decompress(source.read_bytes())
position = 0
names = set()
while True:
    header = archive[position:position + 110]
    if len(header) != 110 or header[:6] != b'070701':
        raise ValueError('Android ramdisk is not a newc archive')
    size = int(header[54:62], 16)
    namesize = int(header[94:102], 16)
    start = position + 110
    name = archive[start:start + namesize - 1]
    if name == b'TRAILER!!!':
        break
    names.add(name)
    position = ((start + namesize + 3) & ~3) + ((size + 3) & ~3)

marker = b'hws10101u-early-boot\0'
assert {b'init', b'fstab.hws10101u'} <= names and marker[:-1] not in names
assert b'system/bin/recovery' not in names
fields = (0, 0o100400, 0, 0, 1, 0, 0, 0, 0, 0, 0, len(marker), 0)
record = b'070701' + ''.join(f'{field:08x}' for field in fields).encode() + marker
record += bytes(-len(record) % 4)
output.write_bytes(archive[:position] + record + archive[position:])
PY
    cpio_source=$output/ramdisk.cpio
fi

cp -- "$baseline/.config" "$output/.config"
"$kernel/scripts/config" --file "$output/.config" \
    --set-str INITRAMFS_SOURCE "$cpio_source" \
    --enable MD --enable BLK_DEV_DM --enable EXT4_FS_SECURITY --disable DEFAULT_SECURITY_DAC --enable SECCOMP --enable SECCOMP_FILTER --enable CGROUP_DEVICE --enable DEFAULT_SECURITY_SELINUX \
    --set-val PANIC_TIMEOUT 0 \
    --set-val CONSOLE_LOGLEVEL_DEFAULT 5 \
    --set-val MESSAGE_LOGLEVEL_DEFAULT 7

make_args=(O="$output" ARCH=arm CROSS_COMPILE="$cross" HOSTCFLAGS=-fcommon)
make -C "$kernel" "${make_args[@]}" olddefconfig
for option in MD BLK_DEV_DM EXT4_FS_SECURITY USB_G_SERIAL SECURITY_SELINUX; do
    grep -qx "CONFIG_${option}=y" "$output/.config"
done
# kbuild 对内置 initramfs 的依赖跟踪不可靠：不删这批产物，新 ramdisk 不会
# 进入 vmlinux/Image，zImage 里仍是上一次的 cpio。
rm -rf "$output/usr/initramfs_data.cpio" "$output/usr/initramfs_data.cpio.gz" \
       "$output/usr/initramfs_data.o" "$output/usr/built-in.o"
make -C "$kernel" "${make_args[@]}" -j"$jobs" zImage hi3620-hws10101u.dtb
fi

# Match the board's previously tested zImage padding and appended-DTB layout.
zimage=$output/arch/arm/boot/zImage
dtb=$output/arch/arm/boot/dts/hi3620-hws10101u.dtb
python3 -I - "$zimage" "$dtb" "$output/kernel-with-dtb.bin" <<'PY'
from pathlib import Path
import sys

zimage, dtb, output = map(Path, sys.argv[1:])
kernel = zimage.read_bytes()
output.write_bytes(kernel + bytes(-len(kernel) % 8) + dtb.read_bytes())
PY

cmdline='console=tty0 loglevel=5 panic=0 rdinit=/init consoleblank=0 idle=poll clk_ignore_unused mem=768M vmalloc=512M ramoops.mem_address=0x3fb29000 ramoops.mem_size=0x100000 ramoops.record_size=0x40000 ramoops.console_size=0x40000 k3lastlog androidboot.hardware=hws10101u androidboot.selinux=permissive security=selinux maxcpus=1 k3nogpu'
boot=$output/boot-hws10101u-los18.1-early.img
"$host_bin/mkbootimg" --header_version 0 --pagesize 2048 --base 0x00000000 \
    --kernel_offset 0x00008000 --ramdisk_offset 0x01000000 \
    --second_offset 0x00f00000 --tags_offset 0x00000100 \
    --kernel "$output/kernel-with-dtb.bin" --cmdline "$cmdline" --output "$boot"
# mkbootimg zeros the addresses for absent sections; the tested legacy header retains them.
python3 -I - "$boot" <<'PY'
import struct
import sys

with open(sys.argv[1], 'r+b') as image:
    magic, _, kernel_addr, ramdisk_size, ramdisk_addr, second_size, second_addr = struct.unpack(
        '<8s6I', image.read(32))
    assert magic == b'ANDROID!' and kernel_addr == 0x8000
    assert (ramdisk_size, ramdisk_addr, second_size, second_addr) == (0, 0, 0, 0)
    image.seek(20)
    image.write(struct.pack('<3I', 0x01000000, 0, 0x00f00000))
PY
if (( $(stat -c %s "$boot") > 8388608 )); then
    printf 'Diagnostic boot image exceeds p11 capacity\n' >&2
    exit 1
fi
sha256sum "$boot"
