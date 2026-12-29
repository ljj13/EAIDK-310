#!/usr/bin/env python3
"""Offline check of an already verified kernel bundle against its Kbuild tree.

Run as an unprivileged user on trusted build outputs. This does not establish
archive provenance or replace P7 signature and archive verification.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def inspect(build, bundle):
    release = (build / 'include/config/kernel.release').read_text().strip()
    check(re.fullmatch(r'\d+\.\d+\.\d+-eaidk310-[a-z0-9]+', release), 'unexpected release')
    manifest = bundle / 'manifest.json'
    data = json.loads(manifest.read_text())
    meta = data['metadata']
    check(meta['kernel_release'] == release, 'manifest release')
    entries = {entry['path']: entry for entry in data['files']}
    check(len(entries) == len(data['files']), 'duplicate entries')
    actual = set()
    for path in bundle.rglob('*'):
        check(not path.is_symlink(), f'unexpected symlink {path}')
        if not path.is_dir() and path != manifest:
            check(path.is_file(), f'not regular {path}')
            actual.add(path.relative_to(bundle).as_posix())
    check(actual == entries.keys(), 'manifest coverage')
    magics = set()
    count = 0
    for name, entry in entries.items():
        path = bundle / name
        check(path.stat().st_size == entry['size'] and digest(path) == entry['sha256'], name)
        if name.endswith('.ko'):
            check(name.startswith(f'root/lib/modules/{release}/'), name)
            values = re.findall(rb'\x00vermagic=([^\x00]+)\x00', b'\0' + path.read_bytes())
            check(len(values) == 1, f'missing or duplicate vermagic {name}')
            magics.add(values[0].decode('ascii').strip())
            count += 1
    check(count > 0 and count == len((build / 'modules.order').read_text().splitlines()), 'module count')
    check(len(magics) == 1 and next(iter(magics)).startswith(release + ' '), 'vermagic')
    proc = subprocess.run(['depmod', '-n', '-e', '-F', str(build / 'System.map'),
                           '-b', str(bundle / 'root'), release], stdout=subprocess.DEVNULL,
                          stderr=subprocess.PIPE, text=True, timeout=120, check=True)
    check(not proc.stderr.strip(), proc.stderr[:1024])
    boot = {key: value for key, value in entries.items() if key.startswith('boot/')}
    check(digest(build / 'arch/arm64/boot/Image') == boot['boot/Image-' + release]['sha256'], 'Image')
    dtb, = [key for key in boot if key.endswith('.dtb')]
    check(digest(build / 'arch/arm64/boot/dts/rockchip/rk3328-eaidk-310.dtb') == boot[dtb]['sha256'], 'DTB')
    check(boot['boot/uInitrd-' + release]['size'] > 64, 'uInitrd')
    return {'metadata': meta, 'files': len(entries), 'modules': count, 'vermagic': magics.pop(),
            'manifest_sha256': digest(manifest), 'config_sha256': digest(build / '.config'),
            'boot': list(boot.values())}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('bundle', type=Path)
    args = parser.parse_args()
    print(json.dumps(inspect(args.build.resolve(), args.bundle.resolve()), sort_keys=True))
