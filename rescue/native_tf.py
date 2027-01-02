#!/usr/bin/env python3
"""Build an experimental offline TF image in a new directory, without loop devices."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'native/tests'))
import rescue_root

REL = '6.12.108-eaidk310-zramfix1'
DTB = 'dtb/rockchip/rk3328-eaidk-310-6.12.108.dtb'
KERNEL = 'e61ba8aa0f095658c6557be4ee108a7a31709b65dba81629c621571907a53cfa'
IDB = 'b0986fbe7129739c08eee9e51fd1ce49b5a241924349e2e49b2304454c4a6a6a'
FIT = 'ffeedcb6607c4cda2e9a87754fec875fd24fc8499af573ad4b865587033b4904'
MIB = 1024**2


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def run(*cmd, **kw):
    return subprocess.check_output(cmd, timeout=180, text=True, **kw)


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def inventory(tree):
    return {str(p.relative_to(tree)): ('link:'+os.readlink(p) if p.is_symlink() else digest(p))
            for p in tree.rglob('*') if p.is_symlink() or p.is_file()}


def emulate(root):
    # Private namespaces; no host disk nodes, network or guest Python.
    def guest(*args):
        return run('unshare', '-Urnm', 'bash', '-ec',
                   'mount -t tmpfs none dev; touch dev/null; mount --bind /dev/null dev/null; '
                   'exec env -i QEMU_CPU=cortex-a53 /usr/sbin/chroot . "$@"', 'guest', *args, cwd=root)
    info = json.loads(guest('/usr/local/bin/eaidk', 'version', '--json'))
    require(info['profile']=='Rescue' and info['raw_abi']==1, info)
    # The restored Full executable must be loadable without the target rootfs.
    tls = '/usr/lib/aarch64-linux-gnu/libssl.so.3'
    loaded = guest('/lib/ld-linux-aarch64.so.1', '--preload', tls, '--list', '/usr/local/bin/eaidk')
    require(tls in loaded, 'missing Full TLS runtime')
    guest('/bin/sh', '-lc', 'set -e; findmnt --version; sfdisk --version; e2fsck -V; '
          'depmod --version; eaidk-rescue --help; eaidk-health --help; eaidk-versions /root list')
    disk = root/'mock.raw'
    with disk.open('xb') as f:
        for lba, seq in [(0x6400, 81), (0x7800, 82)]:
            f.seek(lba*512)
            data = struct.pack('<8sII', b'EA310BS1', 1, seq).ljust(508, b'\0')
            f.write(data+struct.pack('<I', zlib.crc32(data)))
    before = digest(disk)
    result = json.loads(guest('/usr/local/sbin/eaidk-bootstate', 'inspect', '--backend', 'raw',
                              '--raw-image', '/mock.raw', '--strict', '--json'))
    require(result['selected']==1 and digest(disk)==before, 'RAW inspection')
    return info


def build(assets, binaries, dest, work):
    bundle = assets/f'eaidk310-linux-{REL}.tar.zst'
    require(digest(bundle)==KERNEL, 'kernel bundle')
    with (assets/'eaidk-310-uboot.img').open('rb') as f:
        f.seek(64*512)
        idb = f.read(16192*512)
    fit = (assets/'eaidk310-uboot-failsafe-raw-region-8MiB.img').read_bytes()
    require(hashlib.sha256(idb).hexdigest()==IDB and hashlib.sha256(fit).hexdigest()==FIT, 'loader')
    run('tar', '--zstd', '-xf', bundle, '-C', work)
    kernel = work/f'eaidk310-linux-{REL}'
    boot = kernel/'boot'
    root = work/'rootfs'
    run('dumpimage', '-T', 'ramdisk', '-p', '0', '-o', work/'initrd', boot/f'uInitrd-{REL}')
    run('unmkinitramfs', work/'initrd', work/'init')
    rescue_root.build(binaries, root, console=work/'init/usr/bin/busybox')
    root.chmod(0o755)
    mods = root/'usr/lib/modules'/REL
    shutil.copytree(kernel/'root/lib/modules'/REL, mods, symlinks=True)
    deps = (mods/'modules.dep').read_text().splitlines()
    files = {str(p.relative_to(mods)) for p in mods.rglob('*.ko')}
    require(len(files)==len(deps)==2788 and {line.split(':')[0] for line in deps}==files and
            all(set(line.split(':')[1].split()) <= files for line in deps), 'modules')
    ids = [str(uuid.uuid4()), str(uuid.uuid4())]
    (root/'etc/fstab').write_text(f'UUID={ids[1]} / ext4 defaults 0 1\nUUID={ids[0]} /boot ext4 ro,noauto 0 2\n')
    require((boot/DTB).is_file() and (boot/f'Image-{REL}').is_file(), 'boot files')
    (boot/'extlinux').mkdir()
    (boot/'extlinux/extlinux.conf').write_text(
        f'default rescue-{REL}\ntimeout 30\nlabel rescue-{REL}\n'
        f'    linux /Image-{REL}\n    initrd /uInitrd-{REL}\n    fdt /{DTB}\n'
        f'    append root=UUID={ids[1]} rootwait rw rootfstype=ext4 earlycon console=ttyS2,1500000n8 console=tty1\n')
    image = work/'experimental.img'
    with image.open('xb') as f:
        f.truncate(1037*MIB)
    run('sfdisk', image, input='label: gpt\nfirst-lba: 24576\n\nstart=24576,size=1048576,name=boot,type=L\n'
        'start=1073152,size=1048576,name=rootfs,type=L\n')
    with image.open('r+b') as f:
        for pos, data in [(64*512, idb), (8*MIB, fit)]:
            f.seek(pos)
            require(f.write(data)==len(data), 'short loader write')
        for i, tree in enumerate((boot, root)):
            part = work/f'part{i}'
            run('unshare', '-Ur', 'mkfs.ext4', '-q', '-F', '-U', ids[i], '-L', 'rescue-'+tree.name,
                '-O', '^has_journal,^orphan_file,^metadata_csum_seed' if not i else '^orphan_file',
                '-d', tree, part, '512M')
            require(part.stat().st_size==512*MIB, 'partition size')
            f.seek((12+512*i)*MIB)
            with part.open('rb') as src:
                shutil.copyfileobj(src, f, MIB)
        f.flush()
        os.fsync(f.fileno())
    run('sfdisk', '--verify', image)
    table = json.loads(run('sfdisk', '--json', image))['partitiontable']
    require(table['label']=='gpt' and table['sectorsize']==512 and
            [(p['start'],p['size']) for p in table['partitions']]==[(24576,1048576),(1073152,1048576)], 'GPT')
    manifest = dict(kernel=KERNEL, idb=IDB, fit=FIT, physical='NOT_TESTED', uuids=ids, modules=len(files))
    with image.open('rb') as f:
        f.seek(64*512)
        require(f.read(len(idb))==idb and f.read(128*512)==bytes(128*512) and
                f.read(len(fit))==fit and f.tell()==12*MIB, 'loader readback')
        for i, tree in enumerate((boot, root)):
            check = work/f'readback{i}'
            with check.open('xb') as dst:
                for _ in range(512):
                    dst.write(f.read(MIB))
            run('e2fsck', '-fn', check)
            require(run('blkid', '-p', '-s', 'UUID', '-o', 'value', check).strip()==ids[i], 'UUID')
            copied = work/f'copy{i}'
            copied.mkdir()
            report = run('unshare', '-Ur', 'debugfs', '-R', f'rdump / copy{i}', check,
                         cwd=work, stderr=subprocess.STDOUT)
            require(report.startswith('debugfs ') and len(report.splitlines())==1, report[:500])
            for p in tree.rglob('*'):
                rel = p.relative_to(tree)
                # rdump copies only rwx bits. Verify sticky directories on disk first.
                if tree==root and str(rel) in ('tmp', 'var/tmp'):
                    inode = run('debugfs', '-R', f'stat /{rel}', check)
                    require('Mode:  01777' in inode and 'User:     0   Group:     0' in inode, inode)
                    (copied/rel).chmod(0o1777)
                actual = (copied/rel).lstat()
                require(actual.st_mode==p.lstat().st_mode and actual.st_uid==os.getuid() and
                        actual.st_gid==os.getgid(), 'metadata mismatch: '+str(p))
            expected = inventory(tree)
            require(inventory(copied)==expected, 'file readback mismatch: '+tree.name)
            manifest[tree.name] = expected
            if i:
                manifest['native'] = emulate(copied)
    manifest['sha256'] = digest(image)
    out = work/'out'
    out.mkdir()
    image.rename(out/image.name)
    (out/'manifest.json').write_text(json.dumps(manifest, sort_keys=True, indent=2)+'\n')
    (out/'SHA256SUMS').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in sorted(out.iterdir())))
    print(run('sha256sum', '--strict', '-c', 'SHA256SUMS', cwd=out), manifest['sha256'], manifest['native'])
    out.rename(dest)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('assets', 'binaries', 'destination'):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    dest = args.destination.absolute()
    require(os.getuid()!=0 and not os.path.lexists(dest) and
            run('findmnt', '-no', 'FSTYPE', '-T', dest.parent).strip()=='ext4', 'new destination on ext4 required')
    os.umask(0o022)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        build(args.assets.resolve(), args.binaries.resolve(), dest, Path(tmp))
