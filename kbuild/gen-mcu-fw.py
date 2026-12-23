#!/usr/bin/env python3
# Generate a C array header from the vendor-extracted IPPS tables.
arr = '/home/thebrokenmirror/kbuild/ipps-arrays'
out = '/home/thebrokenmirror/kbuild/kack54/arch/arm/mach-hisi/hi3620-mcu-fw.h'

def emit(name, path, size):
    b = open(path, 'rb').read()
    assert len(b) == size, (path, len(b))
    lines = []
    for i in range(0, len(b), 16):
        chunk = b[i:i+16]
        lines.append('\t' + ','.join('0x%02x' % x for x in chunk) + ',')
    return 'static const u8 %s[%d] = {\n%s\n};\n' % (name, size, '\n'.join(lines))

parts = [
    '/* Generated from the vendor build object (out_hisik3v2oem1/ipps2.o),',
    ' * which carries the CS-chip IPPS parameter tables produced from',
    ' * ipps_para_s10.xls. The vendor kernel overwrites the firmware shadow',
    ' * with these for get_chipid() == CS_CHIP_ID (0x36200110), which is this',
    ' * board. */',
    '#ifndef HI3620_MCU_FW_H',
    '#define HI3620_MCU_FW_H',
    emit('ipps_common', f'{arr}/common.bin', 116),
    emit('ipps_cpu_profile', f'{arr}/cpu_profile.bin', 4096),
    emit('ipps_gpu_profile', f'{arr}/gpu_profile.bin', 2048),
    emit('ipps_ddr_profile', f'{arr}/ddr_profile.bin', 2048),
    '#endif',
]
open(out, 'w').write('\n'.join(parts) + '\n')
print('wrote', out, sum(len(open(f'{arr}/{n}.bin','rb').read()) for n in
      ('common','cpu_profile','gpu_profile','ddr_profile')), 'bytes of tables')
