#!/usr/bin/env python3
"""One-time P12 rescue relocation. No package operations or raw writes.

Default: inspect only. --apply requires the exact reviewed plan SHA256 and
an idle, committed board. Keep all originals until a separate reboot review.
"""
import argparse
import ctypes
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

RESCUE = '6.12.108-eaidk310-zramfix1'
STABLE = '6.18.55-eaidk310-wifi3'
PREVIOUS = '6.18.54-eaidk310-zramfix1'
OLD = 'dtbs-6.8.4-rk3328'
PREFIX = 'rockchip-kernel-'
RES = 'rescue/' + RESCUE
DTB = 'rk3328-eaidk-310.dtb'
NORMAL = 'extlinux/extlinux.conf'
CAND = 'extlinux/extlinux-candidate.conf'


def require(test, reason):
    if not test:
        raise ValueError(reason)


def sha(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def regular(base, relative):
    require(re.fullmatch(r'[A-Za-z0-9_./+-]+', relative) and
            not relative.startswith('/') and '..' not in relative.split('/'), relative)
    path = base / relative
    require(path.resolve(strict=True) == path and path.is_file() and path.stat().st_size,
            f'unsafe or empty: {path}')
    return path


def parse(text, uuid):
    entries, default, entry = {}, None, None
    for line in text.splitlines():
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        key, value = line.split(None, 1)
        key = key.upper()
        if key == 'DEFAULT':
            require(default is None, 'duplicate default')
            default = value
        elif key == 'LABEL':
            require(value not in entries, 'duplicate label')
            entries[value] = entry = {}
        elif key in ('MENU', 'TIMEOUT') and entry is None:
            continue
        else:
            require(entry is not None and key in ('LINUX', 'INITRD', 'FDT', 'APPEND')
                    and key not in entry, f'unexpected directive: {key}')
            entry[key] = value
    require(default in entries, 'invalid default')
    for label, obj in entries.items():
        require(len(obj) == 4, f'incomplete entry: {label}')
        roots = [arg for arg in obj['APPEND'].split() if arg.startswith('root=')]
        require(roots == ['root=UUID=' + uuid], f'root mismatch: {label}')
    return default, entries


def plan(boot, modules, uuid):
    require((boot / 'dtb').readlink() == Path(OLD), 'unexpected DTB link')
    require(not (boot / 'rescue').is_symlink() and not (boot / 'rescue').exists(),
            'rescue destination exists; review before retry')
    hashes, copies = {}, {}
    normal = regular(boot, NORMAL).read_text()
    for conf in (NORMAL, CAND):
        path = regular(boot, conf)
        hashes[conf] = sha(path)
        default, entries = parse(path.read_text(), uuid)
        expected = {RESCUE: RESCUE, PREVIOUS: PREVIOUS, STABLE: STABLE,
                    '6.18.55-eaidk310-wifi-p10a': STABLE} if conf == NORMAL else {STABLE+'-test': STABLE}
        require(default == PREFIX + STABLE + ('' if conf == NORMAL else '-test') and
                set(entries) == {PREFIX + k for k in expected}, 'unexpected menu topology')
        for name, rel in expected.items():
            obj = entries[PREFIX + name]
            suffix = '' if rel == RESCUE else '-' + rel
            for key, filename in [('LINUX', 'Image'), ('INITRD', 'uInitrd')]:
                src = filename + suffix
                require(obj[key] == '/' + src, f'{key} mismatch: {name}')
                hashes[src] = sha(regular(boot, src))
                if not suffix:
                    copies[src] = RES + '/' + src
            dtb = obj['FDT'].removeprefix('/dtb/rockchip/')
            require(obj['FDT'] == '/dtb/rockchip/' + dtb and
                    re.fullmatch(r'rk3328-eaidk-310[-.a-zA-Z0-9]*\.dtb', dtb), 'unsafe FDT')
            require((rel == RESCUE) == (dtb == DTB), 'generic DTB reserved for rescue')
            src = OLD + '/rockchip/' + dtb
            hashes[src] = sha(regular(boot, src))
            copies[src] = RES + '/' + dtb if rel == RESCUE else 'dtb/rockchip/' + dtb
            dep = regular(modules, rel + '/modules.dep')
            require(any(':' in line for line in dep.read_text().splitlines()), 'empty modules.dep')
    require(len(copies) == 6, 'expected four distinct device trees')
    replacements = {'/Image': '/' + RES + '/Image', '/uInitrd': '/' + RES + '/uInitrd',
                    '/dtb/rockchip/' + DTB: '/' + RES + '/' + DTB}
    new = re.sub(r'(?im)^([ \t]*(?:LINUX|INITRD|FDT)[ \t]+)(\S+)$',
                 lambda m: m[1] + replacements.get(m[2], m[2]), normal)
    _, updated = parse(new, uuid)
    require(set(replacements.values()) <= set(updated[PREFIX + RESCUE].values()), 'rewrite failed')
    size = sum((boot / src).stat().st_size for src in copies)
    require(shutil.disk_usage(boot).free >= size + 8 * 1024**2, 'insufficient boot space')
    return {'sources': hashes, 'copies': copies, 'bytes': size, 'menu': new}


def exchange(a, b):
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.renameat2(-100, os.fsencode(a), -100, os.fsencode(b), 2):
        raise OSError(ctypes.get_errno(), 'renameat2 exchange failed')


def sync_dir(path):
    fd = os.open(path, os.O_DIRECTORY | os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def publish(boot, spec):
    # Each intermediate menu remains usable: the new real dtb directory also
    # carries the old generic rescue DTB until the menu switch is durable.
    with tempfile.TemporaryDirectory(dir=boot, prefix='.p12-') as tmp:
        stage = Path(tmp)
        for src, dst in spec['copies'].items():
            target = stage / dst
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(regular(boot, src), target)
            with target.open('rb') as f:
                os.fsync(f.fileno())
            require(sha(target) == spec['sources'][src], f'copy mismatch: {src}')
        alias = stage / 'dtb/rockchip' / DTB
        os.link(stage / RES / DTB, alias)
        menu = stage / 'menu'
        with menu.open('x') as f:
            f.write(spec['menu'])
            f.flush()
            os.fsync(f.fileno())
        for sub in (RES, 'rescue', 'dtb/rockchip', 'dtb', '.'):
            sync_dir(stage / sub)
        for src, digest in spec['sources'].items():
            require(sha(regular(boot, src)) == digest, f'changed: {src}')
        require((boot / 'dtb').readlink() == Path(OLD), 'link changed')
        os.rename(stage / 'rescue', boot / 'rescue')
        sync_dir(boot)
        exchange(stage / 'dtb', boot / 'dtb')
        sync_dir(boot)
        os.replace(menu, boot / NORMAL)
        sync_dir(boot / 'extlinux')
        require((boot / NORMAL).read_text() == spec['menu'], 'menu readback failed')
        (boot / 'dtb/rockchip' / DTB).unlink()
        sync_dir(boot / 'dtb/rockchip')
        for src, dst in spec['copies'].items():
            require(sha(regular(boot, dst)) == spec['sources'][src], f'readback: {dst}')


def command(*args):
    return subprocess.check_output(args, text=True).strip()


def gate():
    state = json.loads(Path('/var/lib/eaidk-ota/state.json').read_text())
    require(state['state'] == 'COMMITTED' and state['release'] == STABLE, 'OTA busy')
    raw = json.loads(command('/usr/local/sbin/eaidk-bootstate', 'inspect', '--backend',
                             'raw', '--raw-device', '/dev/mmcblk2', '--json'))
    require(raw['selected'] in (0, 1) and not raw['fail_closed'] and
            raw['bootcount'] == raw['upgrade_available'] == 0 and
            [r['usable'] for r in raw['records']] == [True, True] and
            (raw['lba_a'], raw['lba_b']) == (0x6400, 0x7800), 'RAW not clean')
    return raw


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apply', metavar='PLAN_SHA256')
    args = parser.parse_args()
    boot = Path('/boot')
    require(os.uname().release == STABLE and 'eaidk_ota_trial=' not in Path('/proc/cmdline').read_text(),
            'not on normal wifi3')
    for mount, dev in [('/', '/dev/mmcblk2p2'), ('/boot', '/dev/mmcblk2p1')]:
        require(command('findmnt', '-no', 'SOURCE', '--mountpoint', mount) == dev, 'wrong mount')
    spec = plan(boot, Path('/lib/modules').resolve(), command('findmnt', '-no', 'UUID', '/'))
    digest = hashlib.sha256(json.dumps(spec, sort_keys=True).encode()).hexdigest()
    print(json.dumps({k: v for k, v in spec.items() if k != 'menu'}, indent=2))
    print('PLAN_SHA256=' + digest, flush=True)
    if args.apply is None:
        return
    require(os.geteuid() == 0 and args.apply == digest, 'root and reviewed plan required')
    os.umask(0o022)
    with open('/run/eaidk-p12-migrate.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        before = gate()
        publish(boot, spec)
        require(gate() == before, 'RAW changed during migration')
        print('MIGRATION_READBACK=PASS; reboot validation still required; do not purge')


if __name__ == '__main__':
    main()
