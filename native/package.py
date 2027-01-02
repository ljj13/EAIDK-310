"""Package a trusted Full build; never install on the build machine."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

from staging import digest, require, stage

NAME = 'eaidk-native'
PREFIX = Path('opt') / NAME
NOTICE = Path('usr/share/doc') / NAME / 'copyright'
NATIVE = Path(__file__).resolve().parent
TOOLS = NATIVE.parent/'tools/toolchain'
LIBS = {'ld-linux-aarch64.so.1': 'libc6 (>= 2.41)',
        'libc.so.6': 'libc6 (>= 2.41)', 'libm.so.6': 'libc6 (>= 2.41)',
        'libstdc++.so.6': 'libstdc++6 (>= 14)', 'libgcc_s.so.1': 'libgcc-s1 (>= 14)',
        'libssl.so.3': 'libssl3t64', 'libcrypto.so.3': 'libssl3t64',
        'libz.so.1': 'zlib1g', 'libzstd.so.1': 'libzstd1'}
COMMANDS = {'util-linux': ['dmesg', 'findmnt'], 'fdisk': ['sfdisk'], 'kmod': ['depmod'],
            'iproute2': ['ip', 'ss'], 'iputils-ping': ['ping'], 'wireguard-tools': ['wg'],
            'iperf3': ['iperf3'], 'systemd': ['systemctl'], 'procps': ['sysctl'],
            'nftables': ['nft'], 'e2fsprogs': ['e2fsck']}


def run(*cmd, cwd=None):
    return subprocess.check_output(cmd, cwd=cwd, timeout=120, text=True)


def write(path, data):
    path.write_text(json.dumps(data, sort_keys=True, indent=2)+'\n')


def version(exe, root):
    return json.loads(run('qemu-aarch64-static', '-cpu', 'cortex-a53', '-L', root, exe, 'version', '--json'))


def check_flags(build):
    entries = json.loads((build/'compile_commands.json').read_text())
    flags = ['-mcpu=cortex-a53', '-Os', '-DNDEBUG', '-g1']
    sources = set()
    for entry in entries:
        args = shlex.split(entry['command'])
        require(all(flag in args for flag in flags), entry['file'])
        require([a for a in args if a.startswith('-O')] == ['-Os'], entry['file'])
        require([a for a in args if a.startswith(('-mcpu=', '-march=', '-mtune='))]
                == ['-mcpu=cortex-a53'], entry['file'])
        sources.add(Path(entry['file']).resolve())
    require({NATIVE/'main.cpp', NATIVE/'watchdog/main.c', NATIVE/'lib/raw/codec.c'} <= sources, build)
    return flags


def package(build, revision, dest, epoch):
    require(os.geteuid() != 0 and re.fullmatch('[a-f0-9]{40}', revision), revision)
    for directory in (build, dest.parent, NATIVE):
        require(run('stat', '-fc', '%T', directory).strip() == 'ext2/ext3', directory)
    flags = check_flags(build)
    root = Path(os.environ['EAIDK_SYSROOT'])
    canonical = (TOOLS/'trixie-arm64.json').read_text().replace('\n', '\r\n').encode()
    lock = hashlib.sha256(canonical).hexdigest()
    require(root.name == 'trixie-arm64-'+lock[:16] and
            (root/'trixie-arm64.json').read_text().replace('\n', '\r\n').encode() == canonical, root)
    os.environ.update(LC_ALL='C', SOURCE_DATE_EPOCH=str(epoch), TZ='UTC')
    os.umask(0o022)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        work = Path(tmp)
        out = work/'out'
        out.mkdir()
        tree = work/'tree'
        payload = tree/PREFIX
        payload.mkdir(parents=True, mode=0o700)
        manifest = stage('install', build, payload)
        third_party = build/'headers/usr/share/doc/nlohmann-json3-dev/copyright'
        require(digest(third_party) == '7c38f08817ef2ecc12cbe7a8a955a52de0e746ba48dbbd82fe1f9aeb4eb83df1', third_party)
        notice = (f'EAIDK-310 native utilities, source revision {revision}\n'
                  'https://github.com/ljj13/EAIDK-310\n\nRepository license:\n\n').encode()
        notice += (NATIVE.parent/'LICENSE').read_bytes()
        notice += b'\n\nHeader dependency: nlohmann-json3-dev (Debian notices)\n\n' + third_party.read_bytes()
        (tree/NOTICE).parent.mkdir(parents=True)
        (tree/NOTICE).write_bytes(notice)
        info = version(payload/'usr/local/bin/eaidk', root)
        require(info['profile'] == 'Full' and info['revision'] == revision and info['compiler'] == '16.2.0'
                and info['applets'] == ['health', 'bootstate', 'rescue', 'ota', 'wg'], info)
        deps = {}
        ids = {}
        for name in manifest['files']:
            elf = payload/name
            run(sys.executable, '-B', TOOLS/'check-abi.py', root, elf)
            deps[elf.name] = sorted(re.findall(r'\(NEEDED\).*?\[(.*?)\]', run('readelf', '-Wd', elf)))
            ids[elf.name], = re.findall(r'Build ID: (\w+)', run('readelf', '-n', elf))
            shutil.copyfile(build/(elf.name+'.debug'), out/(elf.name+'.debug'))
        require(deps['eaidk-trial-feed'] == ['ld-linux-aarch64.so.1', 'libc.so.6', 'libz.so.1'], deps)
        require(deps['eaidk-versions'] == ['ld-linux-aarch64.so.1', 'libc.so.6', 'libcrypto.so.3',
                                           'libgcc_s.so.1', 'libm.so.6', 'libstdc++.so.6'], deps)
        packages = sorted({LIBS[lib] for libs in deps.values() for lib in libs})
        write(out/'runtime.json', dict(target='Debian 13 arm64', loader='/lib/ld-linux-aarch64.so.1',
              needed=deps, depends=packages, feature_commands=COMMANDS, python=False, shell=False,
              prerequisites=['P13 WG role, TLS materials, wstunnel and units for gateway operations',
                             'Linux procfs/sysfs, board devices, root and local authorization as applicable',
                             'Fixed production paths require separate activation; package does not activate']))
        write(out/'build.json', dict(**info, build_ids=ids, sysroot_sha256=lock, epoch=epoch,
              prefix='/'+str(PREFIX), layout=manifest, notices={str(NOTICE): digest(tree/NOTICE)},
              cpu='cortex-a53', activation=False, release_flags=flags,
              binutils=run(os.environ['LD'], '--version').splitlines()[0]))
        payload.chmod(0o755)
        tar = out/f'{NAME}_{info["version"]}_arm64.tar.zst'
        run('tar', '--sort=name', '--owner=0', '--group=0', '--numeric-owner', '--mtime=@'+str(epoch),
            '--zstd', '-cf', tar, '-C', tree, 'opt', 'usr')
        control = tree/'DEBIAN/control'
        control.parent.mkdir()
        control.write_text(f'Package: {NAME}\nVersion: {info["version"]}+git{epoch}.{revision[:12]}\n'
                           'Architecture: arm64\nMaintainer: EAIDK Project <maintainer@example.invalid>\n'
                           f'Depends: {", ".join(packages)}\nDescription: EAIDK native utilities (inactive staging payload)\n')
        deb = out/f'{NAME}_{info["version"]}_arm64.deb'
        run('dpkg-deb', '--root-owner-group', '-Zxz', '--build', tree, deb)
        run('dpkg-deb', '-e', deb, work/'control')
        require(list((work/'control').iterdir()) == [work/'control/control'] and
                (work/'control/control').read_bytes() == control.read_bytes(), deb)
        for kind in ('tar', 'deb'):
            unpacked = work/kind
            unpacked.mkdir()
            if kind == 'tar':
                run('tar', '--zstd', '-xf', tar, '-C', unpacked)
            else:
                run('dpkg-deb', '-x', deb, unpacked)
            check = unpacked/PREFIX
            require(set(unpacked.iterdir()) == {unpacked/'opt', unpacked/'usr'} and
                    list((unpacked/'opt').iterdir()) == [check] and not (unpacked/'opt').is_symlink(), kind)
            doc = unpacked/NOTICE
            directory = unpacked/'usr'
            for part in NOTICE.parts[1:]:
                require(not directory.is_symlink() and list(directory.iterdir()) == [directory/part], directory)
                directory /= part
            require(not doc.is_symlink() and doc.is_file() and doc.stat().st_nlink == 1 and
                    doc.stat().st_mode & 0o7777 == 0o644 and doc.read_bytes() == notice, doc)
            require(check.stat().st_mode & 0o7777 == 0o755, check)
            check.chmod(0o700)
            require(stage('verify', build, check) == manifest, kind)
            require(version(check/'usr/local/bin/eaidk', root) == info, kind)
            for name in manifest['files']:
                shutil.copyfile(out/(Path(name).name+'.debug'), (check/name).with_suffix('.debug'))
            run(sys.executable, '-B', NATIVE/'tests/symbols.py', os.environ['OBJCOPY'], os.environ['READELF'],
                'Full', check/'usr/local/bin/eaidk', check/'usr/local/sbin/eaidk-trial-feed',
                check/'usr/local/sbin/eaidk-versions')
        sums = ''.join(f'{digest(p)}  {p.name}\n' for p in sorted(out.iterdir()))
        (out/'SHA256SUMS').write_text(sums)
        print(run('sha256sum', '--strict', '-c', 'SHA256SUMS', cwd=out))
        require(not os.path.lexists(dest), dest)
        out.rename(dest)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('revision')
    parser.add_argument('destination', type=Path)
    parser.add_argument('--epoch', type=int, required=True)
    args = parser.parse_args()
    package(args.build.resolve(), args.revision, args.destination.absolute(), args.epoch)
