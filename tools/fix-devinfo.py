from pathlib import Path
p = Path('/home/thebrokenmirror/kbuild/kack54/drivers/gpu/drm/etnaviv/etnaviv_gpu.c')
s = p.read_text()
old = '\t\tdev_info(dev, "GPU rail not up yet, deferring probe\n");\n'
new = '\t\tdev_info(dev, "GPU rail not up yet, deferring probe\\n");\n'
assert old in s, 'broken dev_info not found'
p.write_text(s.replace(old, new, 1))
print('fixed dev_info string')
