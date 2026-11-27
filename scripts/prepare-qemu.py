#!/usr/bin/env python3
"""Prepare pinned QEMU sources without overwriting unrecognized local edits."""
import argparse
import hashlib
import json
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path

ROOT=Path(__file__).resolve().parent.parent

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def unpack(archive, directory):
    # Only fixed, checksum-pinned source archives are accepted below.
    with tarfile.open(archive) as source:
        base=directory.resolve()
        for member in source.getmembers():
            target=(base/member.name).resolve()
            if not target.is_relative_to(base):
                raise ValueError('archive member escapes extraction directory')
            if member.issym():
                if not (target.parent/member.linkname).resolve().is_relative_to(base):
                    raise ValueError('archive symlink escapes extraction directory')
            if member.islnk() and not (base/member.linkname).resolve().is_relative_to(base):
                raise ValueError('archive hardlink escapes extraction directory')
        source.extractall(directory)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-dir',type=Path,default=ROOT/'third_party/qemu-10.1.3')
    args=parser.parse_args()
    destination=args.source_dir.resolve()
    for line in (ROOT/'qemu/sources.sha256').read_text().splitlines():
        checksum,name=line.split()
        path=ROOT/name
        if not path.exists():raise SystemExit('Missing sources: run ./scripts/fetch-qemu.sh')
        if digest(path)!=checksum:raise SystemExit(f'Source checksum mismatch: {name}')
    if not destination.exists():
        destination.parent.mkdir(parents=True,exist_ok=True)
        with tempfile.TemporaryDirectory(prefix='qemu-unpack-',dir=destination.parent) as temp:
            unpack(ROOT/'downloads/qemu-10.1.3.tar.gz',Path(temp))
            shutil.move(str(Path(temp)/'qemu-10.1.3'),destination)
    manifest=json.loads((ROOT/'qemu/patches/manifest.json').read_text())
    patch=ROOT/'qemu/patches/0001-kotl-ev9-core.patch'
    if digest(patch)!=manifest['patch_sha256']:raise SystemExit('QEMU patch checksum mismatch')
    hashes={name:digest(destination/name) for name in manifest['files']}
    before=all(hashes[name]==state['before'] for name,state in manifest['files'].items())
    after=all(hashes[name]==state['after'] for name,state in manifest['files'].items())
    if before:
        subprocess.run(['patch','--batch','-p1','-i',str(patch)],cwd=destination,check=True)
    elif not after:
        raise SystemExit('QEMU sources contain unrecognized edits or an older patch; use a fresh source directory')
    stamp=destination/'.kotl-source-state.json'
    previous=json.loads(stamp.read_text()) if stamp.exists() else {}
    overlay={}
    for category in ('hw/alpha','target/alpha'):
        for origin in sorted((ROOT/'qemu'/category).glob('*')):
            if origin.suffix not in ('.c','.h'):continue
            relative=f'{category}/{origin.name}'
            target=destination/relative
            current=digest(target) if target.exists() else None
            wanted=digest(origin)
            if current not in (None,wanted,previous.get(relative)):
                raise SystemExit(f'Unrecognized local edit to {target}; refusing to replace it')
            if current!=wanted:shutil.copyfile(origin,target)
            overlay[relative]=wanted
    dependencies=[
        ('keycodemapdb-f5772a6.tar.gz','keycodemapdb-f5772a62ec52591ff6870b7e8ef32482371f22c6','keycodemapdb'),
        ('softfloat-b64af41.tar.gz','berkeley-softfloat-3-b64af41c3276f97f0e181920400ee056b9c88037','berkeley-softfloat-3'),
        ('testfloat-e7af975.tar.gz','berkeley-testfloat-3-e7af9751d9f9fd3b47911f51a5cfd08af256a9ab','berkeley-testfloat-3'),
    ]
    for archive,folder,name in dependencies:
        target=destination/'subprojects'/name
        if (target/'meson.build').exists():continue
        with tempfile.TemporaryDirectory(prefix='qemu-dep-',dir=destination.parent) as temp:
            unpack(ROOT/'downloads'/archive,Path(temp))
            shutil.copytree(Path(temp)/folder,target,dirs_exist_ok=True)
        patches=destination/'subprojects/packagefiles'/name
        if patches.exists():shutil.copytree(patches,target,dirs_exist_ok=True)
    for name,state in manifest['files'].items():
        if digest(destination/name)!=state['after']:raise SystemExit(f'Patched source checksum mismatch: {name}')
    stamp.write_text(json.dumps(overlay,indent=2)+'\n')
    print(f'Prepared Kotl EV9 QEMU source: {destination}')

if __name__=='__main__':main()
