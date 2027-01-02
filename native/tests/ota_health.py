"""Replay legacy cmd_health argv and results; never invoke any actual probe."""
import contextlib
from copy import deepcopy
import io
import json
from pathlib import Path
import runpy
import subprocess
import sys
from types import SimpleNamespace
from unittest.mock import patch

legacy = runpy.run_path(str(Path(__file__).resolve().parents[2] / 'tests/reference/legacy-ota/eaidk-ota'))['cmd_health']
cases = []
answers = []


def case(failure='', expected='fixture', tries=3, regression=None):
    steps = []
    files = {'/boot/extlinux/extlinux.conf': 'DEFAULT stable', '/dev/mmcblk2': '',
             '/sys/class/net/eth0': '', '/dev/zram0': '',
             '/sys/block/zram0/comp_algorithm': 'lzo [lz4]\n',
             '/sys/class/thermal/thermal_zone2/temp': '40500'}
    files.pop(failure, None)
    if failure == 'comp':
        files['/sys/block/zram0/comp_algorithm'] = '[lzo] lz4'
    attempt = 0

    def run(argv):
        nonlocal attempt
        key = argv[0]
        if key in ('ip', 'curl'):
            key += argv[1]
        if key == 'ip-4':
            attempt += 1
        if key in ('systemctl', 'findmnt'):
            key = argv[-1] if 'OPTIONS' not in argv else 'rw'
        value = {'rw': 'rw,relatime', 'is-system-running': 'running', 'dmesg': 'boot ok',
                 'ip-4': 'eth0 UP 192.0.2.11/24', 'ip-6': 'eth0 UP 2001:db8::1/64',
                 'shellcrash': 'active', 'tailscaled': 'active', 'curl-x': '204',
                 'tailscale': '100.64.0.1 eaidk-310 user linux -'}.get(key, '')
        code = 0
        if failure == key or (failure == 'retry' and attempt < 3 and key == 'ping'):
            code, value = 1, ''
        if key == 'dmesg' and failure == 'panic':
            value = 'Oops: log\nKERNEL PANIC and oops'
        if key == 'is-system-running' and failure == 'degraded':
            code, value = 1, 'degraded'
        if key == 'tailscale' and failure == 'peer':
            value = '100.64.0.1 other user linux -\n100.64.0.2 eaidk-310 user linux -'
        if key == 'curl-x' and failure == 'partial':
            code = 28
        if key == 'ip-6' and failure == 'empty':
            value = 'eth0 UP'
        steps.append([argv, code, value])
        return SimpleNamespace(stdout=value, returncode=code)

    args = SimpleNamespace(boot_dir='/boot', state_dir='/unused', json=True,
                           expected_release=expected, network_retries=tries, network_retry_wait=60)
    output = io.StringIO()
    with (patch.dict(legacy.__globals__, run=run, StateStore=lambda _: SimpleNamespace(read=lambda: {})),
          patch('os.geteuid', return_value=0), patch('time.sleep'),
          patch('subprocess.run', return_value=SimpleNamespace(stdout='fixture')),
          patch.object(Path, 'exists', lambda p: str(p) in files),
          patch.object(Path, 'read_text', lambda p: files[str(p)]), contextlib.redirect_stdout(output)):
        rc = legacy(args)
    data = json.loads(output.getvalue())
    del data['checked_at']
    cases.append(dict(files=files, steps=steps, expected=expected, tries=tries))
    if regression:
        assert rc == 0
    answers.append(regression or [rc, data])


for name in ('', 'degraded', 'panic', 'retry', 'rw', '/', '/boot', 'is-system-running', 'comp',
             '/boot/extlinux/extlinux.conf', '/dev/mmcblk2', '/sys/class/net/eth0', '/dev/zram0',
             '/sys/class/thermal/thermal_zone2/temp', 'ip-4', 'ping', 'curl-4', 'ip-6', 'curl-6',
             'nslookup', 'shellcrash', 'curl-x', 'tailscaled', 'tailscale'):
    case(name)
case(expected='')
case('ping', expected='wrong', tries=0)
for name in ('peer', 'partial', 'empty', 'dmesg'):
    case(name, tries=1, regression=6 if name == 'dmesg' else 7)
invalid = [(['ip', '-4'], 'eth0 DOWN 192.0.2.11/24'),
           (['ip', '-6'], 'eth0 DOWN 2001:db8::1/64'),
           (['ip', '-4'], 'eth1 UP 192.0.2.11/24'),
           (['ip', '-4'], 'eth0 UP 192.0.2.11/33'),
           (['ip', '-6'], 'eth0 UP 2001:db8::1/64 tentative'),
           (['tailscale', 'status'], 'unknown eaidk-310 user linux -'),
           (['tailscale', 'status'], '100.64.0.1\x00bad eaidk-310 user linux -')]
for prefix, output in invalid:
    sample = deepcopy(cases[0])
    sample['tries'] = 1
    step, = (s for s in sample['steps'] if s[0][:2] == prefix)
    step[2] = output
    cases.append(sample)
    answers.append(7)
cases.append(dict(files={}, steps=[], expected='', tries=11))
answers.append(None)
result = subprocess.check_output(sys.argv[1:], text=True, input=''.join(json.dumps(c)+'\n' for c in cases))
for i, (line, answer) in enumerate(zip(result.splitlines(), answers, strict=True)):
    actual = json.loads(line)
    if actual:
        assert actual[1].pop('checked_at')
    if isinstance(answer, int):
        actual = actual[0]
    assert actual == answer, (i, actual, answer)
print(f'26 differential, {4 + len(invalid)} fail-closed regressions, 1 budget refusal PASS')
