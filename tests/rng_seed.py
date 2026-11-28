#!/usr/bin/env python3
"""Check that the DTB boot seed is nonzero and refreshed on machine reset."""
from pathlib import Path
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent

def seed(blob):
    total, at, strings = struct.unpack_from('>III', blob, 4)
    stack = []
    while at < total:
        token = struct.unpack_from('>I', blob, at)[0]
        at += 4
        if token == 1:
            end = blob.index(0, at)
            stack.append(blob[at:end].decode())
            at = (end + 4) & ~3
        elif token == 2:
            stack.pop()
        elif token == 3:
            size, name = struct.unpack_from('>II', blob, at)
            at += 8
            name += strings
            prop = blob[name:blob.index(0, name)]
            if stack == ['', 'chosen'] and prop == b'rng-seed':
                assert size == 32
                return blob[at:at+size]
            at = (at + size + 3) & ~3
        elif token == 9:
            break
        else:
            assert token == 4
    raise AssertionError('missing /chosen/rng-seed')

with tempfile.TemporaryDirectory(prefix='kotl-seed-') as temp:
    process = subprocess.Popen([str(ROOT/'build/qemu-kotl/qemu-system-alpha'),
        '-M', 'kotl-ev9', '-m', '64M', '-S', '-display', 'none', '-serial', 'none',
        '-monitor', 'stdio', '-nic', 'none'], stdin=subprocess.PIPE,
        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    def command(text):
        process.stdin.write((text + '\n').encode())
        process.stdin.flush()
    def dump(name):
        path = Path(temp)/name
        command(f'pmemsave 0x01100000 1048576 "{path}"')
        for _ in range(100):
            if path.exists() and path.stat().st_size == 1048576:
                return seed(path.read_bytes())
            if process.poll() is not None:
                raise RuntimeError(process.stderr.read().decode())
            time.sleep(0.05)
        raise AssertionError('DTB dump timed out')
    try:
        first = dump('first.dtb')
        command('system_reset')
        time.sleep(0.3)
        second = dump('second.dtb')
        assert any(first) and any(second) and first != second
        print('PASS: nonzero DTB entropy is refreshed on reset (seed bytes not logged)')
    finally:
        process.terminate()
        process.wait(timeout=5)
