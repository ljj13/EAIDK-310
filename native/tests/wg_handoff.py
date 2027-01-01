"""Real multicall health -> diagnose, compared with P13 functions in a netns.

Root only; pass host binary, ARM64 Full binary and target sysroot. The ARM
child exec needs a persistent qemu-aarch64 binfmt handler. No host mounts.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

if os.geteuid() or os.path.samefile('/proc/self/ns/net', '/proc/1/ns/net') or not __debug__:
    raise SystemExit('requires unshare -n, root and enabled assertions')
host, arm, sysroot = map(Path, sys.argv[1:])
legacy = Path('tools/wireguard/eaidk-wg').read_text()
functions = legacy[legacy.index('diagnose() {'):legacy.index('recover() {')]


def test(root, binary, target):
    def put(name, text, mode=0o644):
        p = root / name.lstrip('/')
        p.parent.mkdir(exist_ok=True, parents=True)
        p.write_text(text)
        p.chmod(mode)

    def copy(path, dest):
        p = root / dest.lstrip('/')
        p.parent.mkdir(exist_ok=True, parents=True)
        shutil.copy(path, p)

    runtime = ['libc.so.6', 'libm.so.6', 'libgcc_s.so.1', 'libstdc++.so.6',
               'libssl.so.3', 'libcrypto.so.3', 'libz.so.1', 'libzstd.so.1']
    for lib in runtime:
        src = Path('/lib/x86_64-linux-gnu') / lib
        if lib in ('libgcc_s.so.1', 'libstdc++.so.6'):
            src = Path(os.environ['P14_HOST_LIB']) / lib
        copy(src, '/lib/x86_64-linux-gnu/' + lib)
    copy('/lib64/ld-linux-x86-64.so.2', '/lib64/ld-linux-x86-64.so.2')
    copy('/bin/dash', '/bin/sh')
    if target:
        libs = sysroot / 'usr/lib/aarch64-linux-gnu'
        for lib in runtime:
            copy(libs / lib, '/lib/aarch64-linux-gnu/' + lib)
        copy(libs / 'ld-linux-aarch64.so.1', '/lib/ld-linux-aarch64.so.1')
    copy(binary, '/eaidk')
    alias = root / 'usr/local/sbin/eaidk-wg'
    alias.parent.mkdir(parents=True)
    alias.symlink_to('/eaidk')
    (root / 'proc/self').mkdir(parents=True)
    (root / 'proc/self/exe').symlink_to('/eaidk')
    put('/run/eaidk-wg/guard.state', '2 10 4 22 3 tunnel\n')
    put('/proc/123/cmdline', '/usr/local/bin/wstunnel\0client\0--tls-verify-certificate\0--tls-sni-override\0test.internal\0')
    procenv = 'SSL_CERT_FILE=/etc/eaidk-wg/wss-ca.pem\0SSL_CERT_DIR=/etc/eaidk-wg/empty-trust\0'
    put('/proc/123/environ', procenv)
    put('/dev/null', '')
    stubs = {'systemctl': 'test "$1" = show || exit 1; echo 123',
             'ping': 'echo "rtt min/avg/max/mdev = 1.000/2.321/4.333/0.230 ms"',
             'ss': 'echo "pid=1234, cubic cwnd:9"; echo "pid=123, secret bbr rtt:12/2 cwnd:10 mss:1220 retrans:0/1 bytes_retrans:12 snd_wnd:20"',
             'iperf3': 'echo "$*"'}
    for name, body in stubs.items():
        put('/usr/bin/' + name, '#!/bin/sh\n' + body + '\n', 0o755)

    def cli(*args):
        p = subprocess.run(['chroot', root, *args], timeout=20, capture_output=True, text=True)
        assert p.returncode != 127, (args, p.stderr)
        return p.returncode, p.stdout

    def health():
        rc, text = cli('/eaidk', 'health', 'wireguard', '--json')
        assert rc == 0, (rc, text)
        return json.loads(text)['diagnostics']

    for role in ['board', 'server']:
        put('/etc/eaidk-wg/role', role + '\n')
        put('/etc/eaidk-wg/' + role + '.env', 'WG_ADDRESS=10.66.0.2/24\nWG_TLS_SERVER_NAME=test.internal\n')
        failure = 'tls_live=failed-or-unreachable' if role == 'board' else 'tls_disk=invalid'
        oracle = 'set -eo pipefail\nROLE=' + role + '\nIFACE=wg-eaidk\nWG_ADDRESS=10.66.0.2/24\n'
        oracle += 'die() { exit 1; }\ntimeout() { shift 3; "$@"; }\ncert_status() { echo ' + failure + '; return 1; }\n'
        oracle += '\n'.join(name + '() { ' + body + '; }' for name, body in stubs.items()) + '\n'
        oracle += functions.replace('/run/eaidk-wg/', str(root) + '/run/eaidk-wg/').replace('/proc/$pid/', str(root) + '/proc/$pid/')
        oracle += '\nWG_TLS_SERVER_NAME=test.internal\n"$@"\n'
        for args in [('diagnose',), ('benchmark',), ('benchmark', 'up'), ('benchmark', 'down'), ('benchmark', 'bad')]:
            old = subprocess.run(['bash', '-c', oracle, 'fixture', *args], capture_output=True, text=True, timeout=5)
            actual = cli('/usr/local/sbin/eaidk-wg', *args)
            assert actual == (old.returncode, old.stdout), (role, args, actual, old)
            if args[0] == 'diagnose':
                expected = dict(line.rstrip().split('=', 1) for line in old.stdout.splitlines())
                assert failure in old.stdout and 'secret' not in old.stdout
                data = health()
                assert data == dict(expected, exit_code=1), data
        alias.unlink()
        assert health() == data
        put('/usr/local/sbin/eaidk-wg', '#!/bin/sh\necho invoked >/foreign\necho strict_process=true\n', 0o755)
        assert health() == data and not (root / 'foreign').exists()
        alias.unlink()
        alias.symlink_to('/eaidk')
        if role == 'board' and not target:
            # Each subprocess is within its own deadline, but together exceed 15 seconds.
            copy('/usr/bin/sleep', '/usr/bin/sleep')
            for name, delay in [('systemctl', '4.7'), ('ping', '5.8'), ('ss', '4.7')]:
                guard = 'test "$1" = show || exit 1\n' if name == 'systemctl' else ''
                put('/usr/bin/' + name, '#!/bin/sh\n' + guard + '/usr/bin/sleep ' + delay + '\n' + stubs[name] + '\n', 0o755)
            slow = health()
            assert slow == data, slow
            for name in ('systemctl', 'ping', 'ss'):
                put('/usr/bin/' + name, '#!/bin/sh\n' + stubs[name] + '\n', 0o755)
    (root / 'etc/eaidk-wg/role').unlink()
    assert health() == {'exit_code': 1}
    # QEMU user-mode emulates /proc/self/exe even without this fixture link.
    if not target:
        (root / 'proc/self/exe').unlink()
        assert health() == {'exit_code': 127}
    print(binary, '10 CLI comparisons, 6 health handoffs, missing role rejected')


for exe in (host, arm):
    with tempfile.TemporaryDirectory() as d:
        test(Path(d), exe, exe == arm)
