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


def build(binaries, target, *, console=None):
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
        pending['usr/local/bin/eaidk'] = binaries / 'eaidk'
        if console is None:
            for name in ('eaidk-trial-feed', 'rescue-volumes-test'):
                pending['usr/local/bin/' + name] = binaries / name
        else:
            if sysroot.digest(console) != 'a5df56c290d19ee5515920ac1bde02a5682627587740334080e30675e1df89e5':
                raise ValueError('expected BusyBox from pinned 6.12.108 initramfs')
            shutil.copyfile(console, root/'usr/bin/busybox')
            pending['usr/bin/busybox'] = root/'usr/bin/busybox'
            pending['usr/local/sbin/eaidk-versions'] = binaries/'eaidk-versions'
        loader = 'usr/lib/ld-linux-aarch64.so.1'
        multi = 'usr/lib/aarch64-linux-gnu/'
        pending[loader] = root / multi / Path(loader).name
        if console is not None:
            # Full needs libssl in addition to Rescue's libcrypto when validating a restored slot.
            pending[multi + 'libssl.so.3'] = root / multi / 'libssl.so.3'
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
        if console is not None:
            setup_console(target)
        print('ARM64 ELFs:', sum(not p.is_symlink() and p.is_file() for p in (target/'usr').rglob('*')))


def setup_console(target):
    """Local rescue only: no network daemon, test harness or eMMC automount."""
    for folder in ('sys', 'boot', 'run', 'root', 'dev/pts'):
        (target/folder).mkdir(parents=True)
    for name in ('bin', 'sbin'):
        (target/name).symlink_to('usr/'+name)
    (target/'usr/sbin/init').symlink_to('../bin/busybox')
    for name in ('sh', 'mount', 'umount', 'ls', 'cat', 'cp', 'mkdir', 'sync', 'sha256sum',
                 'reboot', 'poweroff', 'blkid', 'dmesg', 'modprobe', 'vi', 'df', 'du', 'mv'):
        (target/'usr/bin'/name).symlink_to('busybox')
    for name in ('health', 'bootstate'):
        (target/('usr/local/sbin/eaidk-'+name)).symlink_to('../bin/eaidk')
    (target/'etc/mtab').symlink_to('/proc/self/mounts')
    (target/'etc/inittab').write_text(
        '::sysinit:/bin/mount -o remount,rw /\n'
        'ttyS2::askfirst:/bin/sh -l\n'
        '::shutdown:/bin/sync\n'
        '::shutdown:/bin/umount -a -r\n')
    (target/'etc/profile').write_text(
        'export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin HOME=/root\n'
        'umask 077\n'
        'echo "EAIDK-310 offline rescue (experimental); run eaidk-rescue status"\n')
    (target/'etc/passwd').write_text('root:!:0:0:root:/root:/bin/sh\n')
    (target/'etc/group').write_text('root:x:0:\n')
    (target/'root').chmod(0o700)
    (target/'tmp').chmod(0o1777)
    (target/'var/tmp').chmod(0o1777)


if __name__ == '__main__':
    build(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
