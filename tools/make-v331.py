from pathlib import Path

src = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v325.sh')
s = src.read_text()
s = s.replace('boot-ack54-los18-v325.img', 'boot-ack54-los18-v331.img', 1)
dst = Path('/home/thebrokenmirror/kbuild/build-ack54-los18-v331.sh')
dst.write_text(s)
dst.chmod(0o755)
print('wrote', dst)
