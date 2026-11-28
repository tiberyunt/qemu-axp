#!/usr/bin/env python3
"""Boot real PAL images; reject malformed images before executing their code."""
from pathlib import Path
import importlib.util
import struct
import subprocess

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / 'build/pal-image'
OUT.mkdir(parents=True, exist_ok=True)
spec = importlib.util.spec_from_file_location('builder', ROOT/'scripts/make-pal-image.py')
builder = importlib.util.module_from_spec(spec)
spec.loader.exec_module(builder)
QEMU = ROOT/'build/qemu-kotl/qemu-system-alpha'
CROSS = str(ROOT/'toolchain/bin/alpha-linux-gnu-')


def run(name, data, model='pal', error=None):
    path = OUT/(name+'.kpal')
    path.write_bytes(data)
    result = subprocess.run([str(QEMU), '-M', f'kotl-ev9,model={model},pal-image={path}',
                             '-m', '128M', '-display', 'none', '-serial', 'stdio',
                             '-monitor', 'none', '-nic', 'none'],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=8)
    text = result.stdout.decode(errors='replace')
    (OUT/(name+'.log')).write_text(text)
    if error:
        assert result.returncode != 0 and error in text, (name, text)
    else:
        assert result.returncode == 0 and 'HANDOFF PASS' in text and 'HANDOFF FAIL' not in text, (name, text)
    print(name+': PASS', flush=True)


for model, fast, flags in [('pal', 0, 0x62), ('pal', 1, 0x72), ('full-pal', 1, 0x62)]:
    name = model+f'-fast{fast}'
    subprocess.run([CROSS+'gcc', '-c', '-mcpu=ev67', f'-DTEST_MODEL={1 if model == "pal" else 2}',
                    f'-DTEST_FAST={fast}', str(ROOT/'tests/pal-image.S'), '-o', str(OUT/'test.o')], check=True)
    subprocess.run([CROSS+'ld', '-Ttext=0', '-e', '_start', '-o', str(OUT/'test.elf'), str(OUT/'test.o')], check=True)
    subprocess.run([CROSS+'objcopy', '-O', 'binary', '-j', '.text', str(OUT/'test.elf'), str(OUT/'test.bin')], check=True)
    image = builder.build((OUT/'test.bin').read_bytes(), flags=flags)
    run(name, image, model)
# Validation order must fail before any guest code executes.
for name, offset, value, error in [
    ('reserved-flag', 28, 0x66, 'flags'),
    ('unknown-feature', 32, 1 << 31, 'capability'),
    ('software-refill', 28, 0x6a, 'refill'),
    ('reserved-header', 140, 1, 'reserved'),
    ('payload-overlap', 64, 128, 'bounds'),
    ('full-needs-legacy', 28, 0x60, 'flags'),
    ('unaligned-load', 40, 65535, 'bounds'),
]:
    bad = bytearray(image)
    struct.pack_into('<I', bad, offset, value)
    run(name, bad, 'full-pal', error)
bad = bytearray(image)
bad[-1] ^= 1
run('digest-corruption', bad, error='digest mismatch')
run('trailing-junk', image+b'bad', error='trailing')
bad = bytearray(image)
bad.extend(b'\x00'*64)
struct.pack_into('<II', bad, 124, len(image)-4, 68)
run('signature-overlap', bad, error='signature range')
# Permissive skips trust only: a structurally bounded signature is allowed.
bad = bytearray(image)
bad.extend(b'not authenticated')
struct.pack_into('<II', bad, 124, len(image), 17)
run('permissive-bounded-signature', bad, 'full-pal')
print('PAL image loader: 14 checks passed')
