#!/usr/bin/env python3
"""Gate trusted, dynamically linked project executables against a locked root."""
import argparse
import os
from pathlib import Path
import re
import subprocess

INTERP = '/lib/ld-linux-aarch64.so.1'
MAX = {'GLIBC': (2, 41), 'GLIBCXX': (3, 4, 33), 'CXXABI': (1, 3, 15), 'GCC': (14, 0, 0)}


def check(ok, message):
    if not ok:
        raise SystemExit(message)


def readelf(path, option):
    return subprocess.check_output(['readelf', '-W', option, path], text=True,
                                   env={'LC_ALL': 'C', 'PATH': '/usr/bin:/bin'})


def symbols(path):
    required, exported = set(), set()
    for line in readelf(path, '--dyn-syms').splitlines():
        fields = line.split()
        if len(fields) < 8 or not fields[0].endswith(':') or not fields[0][:-1].isdigit():
            continue
        _, _, _, _, bind, vis, index, name = fields[:8]
        if index == 'UND':
            if bind != 'WEAK':
                required.add(name)
        elif bind != 'LOCAL' and vis in ('DEFAULT', 'PROTECTED'):
            exported.add(name.replace('@@', '@'))
            if '@@' in name:
                exported.add(name.split('@')[0])
    return required, exported


def verify(root, exe):
    hdr = readelf(exe, '-h')
    for marker in ('ELF64', 'little endian', 'AArch64'):
        check(marker in hdr, 'wrong ELF: ' + marker)
    check(f'[Requesting program interpreter: {INTERP}]' in readelf(exe, '-l'), 'wrong loader')
    loader = (root / INTERP[1:]).resolve(strict=True)
    check(loader.is_relative_to(root), 'loader escapes root')
    seen, need, have = set(), set(), set()
    queue = [exe, loader]
    while queue:
        path = queue.pop()
        if path in seen:
            continue
        seen.add(path)
        dyn = readelf(path, '-d')
        check(not re.search(r'\((RUNPATH|RPATH)\)', dyn), f'embedded search path: {path}')
        req, exp = symbols(path)
        need.update(req)
        have.update(exp)
        for name in re.findall(r'\(NEEDED\).*?\[(.*?)\]', dyn):
            check('/' not in name, 'invalid dependency')
            choices = [root / prefix / name for prefix in ('lib/aarch64-linux-gnu',
                       'usr/lib/aarch64-linux-gnu', 'lib', 'usr/lib')]
            dep = next((p.resolve() for p in choices if p.is_file()), None)
            check(dep and dep.is_relative_to(root), f'not in sysroot: {name}')
            queue.append(dep)
    check(not need - have, f'unresolved: {sorted(need - have)[:10]}')
    for family, limit in MAX.items():
        versions = [tuple(map(int, v.split('.'))) for v in re.findall(
            rf'@{family}_([0-9.]+)\b', '\n'.join(symbols(exe)[0]))]
        if versions:
            check(max(versions) <= limit, f'{family} above board ceiling')
            print(family, '.'.join(map(str, max(versions))))
    subprocess.run(['/usr/bin/qemu-aarch64-static', '-cpu', 'cortex-a53', '-L', root,
                    loader, '--inhibit-cache', '--list', exe], check=True, timeout=20,
                   env={'LC_ALL': 'C', 'PATH': os.defpath})
    print(exe.name, 'resolved', len(need), 'strong imports across', len(seen), 'ELFs')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('sysroot', type=Path)
    parser.add_argument('executables', nargs='+', type=Path)
    args = parser.parse_args()
    for executable in args.executables:
        verify(args.sysroot.resolve(strict=True), executable.resolve(strict=True))
