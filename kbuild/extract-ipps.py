import struct, os
p = '/home/thebrokenmirror/kbuild/out_hisik3v2oem1/arch/arm/mach-k3v2/ipps2.o'
b = open(p, 'rb').read()
ro = 0x2158          # .rodata file offset
assert struct.unpack_from('<I', b, 0)[0] == 0x464c457f, 'not ELF'
out = '/home/thebrokenmirror/kbuild/ipps-arrays'
os.makedirs(out, exist_ok=True)
blobs = {'common': (0x0c, 116), 'cpu_profile': (0x80, 4096),
         'gpu_profile': (0x1080, 2048), 'ddr_profile': (0x1880, 2048)}
for name, (off, size) in blobs.items():
    data = b[ro + off: ro + off + size]
    open(f'{out}/{name}.bin', 'wb').write(data)
    print(name, len(data), 'bytes')

cpu = open(f'{out}/cpu_profile.bin', 'rb').read()
print('\nbuilt-in CS cpu_profile:')
for i in range(16):
    e = cpu[i*256:(i+1)*256]
    freq = struct.unpack_from('>H', e, 0)[0]
    if freq == 0:
        break
    print('  idx %2d freq %4u MHz avs2_low=%3d avs4_low=%3d vol=%3d' %
          (i, freq, e[9], e[11], e[23]))
