"""Offline CLI comparison. Run after sourcing tools/toolchain/env.sh on ext4."""
import ctypes
import json
import mmap
import os
from pathlib import Path
import random
import re
import runpy
import shutil
import statistics
import subprocess
import sys
import tempfile

repo = Path(__file__).resolve().parents[2]
build = Path(sys.argv[1]).resolve()
if os.geteuid() == 0 or subprocess.check_output(['stat', '-fc', '%T', build]).strip() != b'ext2/ext3':
    raise SystemExit('run unprivileged in an ext4 build tree')
env = dict(PATH='/usr/bin:/bin', LC_ALL='C', PYTHONDONTWRITEBYTECODE='1')
qemu = ['/usr/bin/qemu-aarch64-static', '-cpu', 'cortex-a53', '-L', os.environ['EAIDK_SYSROOT']]
rng = random.Random(310)


def evict(path):
    # Only the private script or executable, never shared libs or system caches.
    with path.open('rb') as stream:
        fd = stream.fileno()
        os.fsync(fd)
        os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
        with mmap.mmap(fd, 0, access=mmap.ACCESS_COPY) as mem:
            pages = (len(mem) + mmap.PAGESIZE - 1) // mmap.PAGESIZE
            vec = (ctypes.c_ubyte * pages)()
            addr = ctypes.addressof(ctypes.c_char.from_buffer(mem))
            if ctypes.CDLL(None).mincore(ctypes.c_void_p(addr), ctypes.c_size_t(len(mem)), vec) or any(vec):
                raise RuntimeError('entry still resident')


def trace(command, runtime, path, expected):
    out = subprocess.check_output(['/usr/bin/strace', '-f', '-qq', '-o', path, *command],
                                  env=runtime, timeout=15)
    assert json.loads(out) == expected
    rows = path.read_text(errors='replace').splitlines()
    calls = [s for s in rows if re.match(r'^\d+\s+\w+\(', s)]
    execs = sum(bool(re.search(r'\bexecve(at)?\(.* = 0$', s)) for s in calls)
    assert execs >= 1
    return dict(syscalls=len(calls), extra_exec=execs - 1,
                fork_attempts=sum(bool(re.search(r'\b(?:v?fork|clone3?)\(', s))
                                  and 'CLONE_THREAD' not in s for s in calls),
                opens=sum(bool(re.search(r'\bopen(at2?)?\(', s)) for s in calls),
                read_bytes=sum(int(n) for n in re.findall(
                    r'\b(?:read|pread64|readv)\(.* = (\d+)$', '\n'.join(calls), re.M)))


def compare(base, app, args):
    script = base/f'eaidk-{app}'
    shutil.copy(repo/'ota'/script.name, script)
    cases = [('python', script, ['/usr/bin/python3', '-B', script, *args], env),
             ('host', base/'host/eaidk', [base/'host/eaidk', app, *args],
              dict(env, LD_LIBRARY_PATH=os.environ['LD_LIBRARY_PATH'])),
             ('qemu', base/'arm/eaidk', [*qemu, base/'arm/eaidk', app, *args], env)]
    expected = json.loads(subprocess.check_output(cases[0][2], env=env, timeout=10))
    stats = {k: {'cold': [], 'warm': []} for k, *_ in cases}
    for i in range(31):
        rng.shuffle(cases)
        for key, entry, cmd, runtime in cases:
            for mode in (['cold', 'warm'] if i < 11 else ['warm']):
                if mode == 'cold':
                    evict(entry)
                p = subprocess.run([base/'measure', *cmd], capture_output=True, check=True,
                                   timeout=15, env=runtime)
                assert json.loads(p.stdout) == expected
                wall, cpu, rss, reads, writes = map(int, p.stderr.split())
                stats[key][mode].append((wall, cpu, rss, reads, writes))
    for key, _, cmd, runtime in cases:
        summary = {mode: list(map(statistics.median, zip(*samples)))
                   for mode, samples in stats[key].items()}
        print(app, key, summary, trace(cmd, runtime, base/'trace', expected), flush=True)


with tempfile.TemporaryDirectory(dir=build) as tmp:
    root = Path(tmp)
    subprocess.run([os.environ['HOSTCC'], '-std=c23', '-Wall', '-Wextra', '-Wpedantic', '-Wformat=2',
                    '-Wconversion', '-Wshadow', '-Werror', '-Os', Path(__file__).with_name('measure.c'),
                    '-o', root/'measure'], check=True, timeout=30)
    for profile, name in [('host-Development', 'host'), ('arm64-Full', 'arm')]:
        (root/name).mkdir()
        shutil.copy(build/profile/'eaidk', root/name/'eaidk')
    encode = runpy.run_path(str(repo/'tests/reference/legacy-ota/eaidk-bootstate'))['raw_encode']
    disk = root/'offline.img'
    with disk.open('wb') as f:
        for lba, seq in [(0x6400, 77), (0x7800, 78)]:
            f.seek(512*lba)
            f.write(encode(seq, 0, 0))
    compare(root, 'bootstate', ['inspect', '--backend', 'raw', '--raw-image', disk, '--strict', '--json'])
    history = root/'state/history'
    history.mkdir(parents=True)
    for i in range(25):
        (history/f'{i:02}.json').write_text(json.dumps(dict(at=str(i), event='fixture')))
    compare(root, 'ota', ['--state-dir', history.parent, '--json', 'history'])
