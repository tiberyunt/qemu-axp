#!/usr/bin/env python3
"""Refresh the core patch and hashes from the local prepared QEMU tree."""
from pathlib import Path
import json,hashlib,tarfile,difflib
r=Path(__file__).resolve().parent.parent;m=json.loads((r/'qemu/patches/manifest.json').read_text());chunks=[]
m['files'].setdefault('target/alpha/mem_helper.c',{})
with tarfile.open(r/'downloads/qemu-10.1.3.tar.gz') as archive:
 for name,state in m['files'].items():
  before=archive.extractfile('qemu-10.1.3/'+name).read();after=(r/'third_party/qemu-10.1.3'/name).read_bytes()
  state['before']=hashlib.sha256(before).hexdigest();state['after']=hashlib.sha256(after).hexdigest()
  chunks.extend(difflib.unified_diff(before.decode().splitlines(True),after.decode().splitlines(True),fromfile='a/'+name,tofile='b/'+name))
p=r/'qemu/patches/0001-kotl-ev9-core.patch';p.write_text(''.join(chunks));m['patch_sha256']=hashlib.sha256(p.read_bytes()).hexdigest();(r/'qemu/patches/manifest.json').write_text(json.dumps(m,indent=2)+'\n')
