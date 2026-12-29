#!/usr/bin/env python3
"""Assemble an ELF-only trixie test root. Run as an unprivileged user on ext4."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
tools = here.parents[1] / 'tools/toolchain'
sys.path.insert(0, str(tools))
import sysroot  # noqa: E402


def build(binaries, target):
    if not os.getuid() or subprocess.check_output(['findmnt', '-no', 'FSTYPE', '-T', target.parent],
                                                 text=True).strip() != 'ext4':
        sys.exit('unprivileged ext4 required')
    target.mkdir(mode=0o700)
    records = json.loads((here / 'rescue-runtime.json').read_text())
    base = json.loads(sysroot.LOCK.read_text())
    for name in ('libc6', 'libgcc-s1', 'libstdc++6', 'libssl3t64', 'libzstd1', 'zlib1g'):
        records[name] = base[name]
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / 'lib').symlink_to('usr/lib')
        for name, record in records.items():
            deb = sysroot.package(name, record, sysroot.BASE / 'cache/trixie-arm64')
            subprocess.run(['dpkg-deb', '-x', deb, root], check=True)
        for folder in ('usr/bin', 'usr/sbin', 'usr/local/bin', 'usr/local/sbin', 'usr/lib/aarch64-linux-gnu', 'proc', 'dev',
                       'mnt', 'tmp', 'var/tmp', 'etc'):
            (target / folder).mkdir(parents=True, exist_ok=True)
        (target / 'lib').symlink_to('usr/lib')
        pending = {p: root / p for p in ('usr/bin/findmnt', 'usr/sbin/sfdisk', 'usr/sbin/e2fsck', 'usr/sbin/depmod')}
        for name in ('eaidk', 'eaidk-trial-feed', 'rescue-volumes-test'):
            pending['usr/local/bin/' + name] = binaries / name
        loader = 'usr/lib/ld-linux-aarch64.so.1'
        multi = 'usr/lib/aarch64-linux-gnu/'
        pending[loader] = root / multi / Path(loader).name
        # kmod dlopens the XZ decoder for compressed module trees.
        pending[multi + 'liblzma.so.5'] = root / multi / 'liblzma.so.5'
        while pending:
            rel, src = pending.popitem()
            dest = target / rel
            if dest.exists():
                continue
            if not src.resolve().is_relative_to(root) and not src.resolve().is_relative_to(binaries):
                sys.exit(f'outside source tree: {src}')
            info = subprocess.check_output(['readelf', '-Whld', src], text=True, env={'LC_ALL': 'C'})
            if not re.search(r'Machine:\s+AArch64', info):
                sys.exit(f'not AArch64: {src}')
            shutil.copyfile(src, dest)
            dest.chmod(0o755)
            for soname in re.findall(r'Shared library: \[(.*?)\]', info):
                if soname != Path(loader).name:
                    pending[multi + soname] = root / multi / soname
        (target / 'usr/local/sbin/eaidk-rescue').symlink_to('../bin/eaidk')
        print('ARM64 ELFs:', sum(p.is_file() and not p.is_symlink() for p in target.rglob('*')))


if __name__ == '__main__':
    build(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
