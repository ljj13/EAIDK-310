"""Emit deterministic legacy observations on Linux. Run unprivileged on ext4.

Only synthetic inputs; never run a recovery, network or watchdog operation.
The JSON is a differential oracle, not approval of historical defects.
"""
import ast
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OTA = ROOT / 'tests/reference/legacy-ota/eaidk-ota'
RAW = ROOT / 'tests/reference/legacy-ota/eaidk-bootstate'
FEED = ROOT / 'tests/reference/legacy-ota/templates/eaidk-trial-feed'
HEALTH = ROOT / 'tools/eaidk-health'


def observe(tmp):
    results = {}

    def case(name, rc, command, *, decode=False, env=None):
        child = subprocess.run(command, cwd=tmp, stdin=subprocess.DEVNULL,
                               env={'PATH': '/usr/bin:/bin', 'LC_ALL': 'C', **(env or {})},
                               capture_output=True, text=True, timeout=5)
        if child.returncode != rc:
            raise RuntimeError((name, child.returncode, child.stderr))
        results[name] = {'exit': rc, 'stderr': bool(child.stderr),
                         'stdout': json.loads(child.stdout) if decode else bool(child.stdout)}

    py = [sys.executable, '-IB']
    ota = py + [OTA, '--json', '--backend', 'none', '--state-dir', 'state',
                '--boot-dir', 'boot', '--run-dir', 'run', '--modules-dir', 'modules']
    (tmp / 'state').mkdir()
    (tmp / 'state/state.json').write_text(json.dumps({
        'state': 'IDLE', 'updated': '2026-01-01T00:00:00+00:00', 'history': []}))
    for verb in ('status', 'history'):
        case('ota-' + verb, 0, ota + [verb], decode=True)
    case('ota-option-order', 2, py + [OTA, 'status', '--json'])
    case('health-no-view', 2, py + [HEALTH])
    case('wg-unprivileged', 1, ['bash', ROOT / 'tools/wireguard/eaidk-wg', 'status'])
    rescue = ['bash', ROOT / 'rescue/eaidk-rescue']
    case('rescue-no-forward', 1, rescue + ['bootstate', 'arm'])
    case('rescue-no-confirm', 1, rescue + ['uboot-restore'])

    # Compare runtime values, not the source representation of shell escapes.
    embedded = runpy.run_path(str(OTA))
    for name, path in [('TRIAL_FEED_SCRIPT', FEED), ('TRIAL_FEED_UNIT', FEED.with_suffix('.service'))]:
        results[name + '_matches_template'] = embedded[name] == path.read_text()
    (tmp / 'conf').write_text('APPEND eaidk_ota_trial=fixture\n')
    for label, rc in [('ordinary', 0), ('eaidk_ota_trial=other', 3), ('eaidk_ota_trial=fixture', 1)]:
        case('feed-' + label, rc, ['sh', FEED], env={'EAIDK_TEST_CMDLINE': label,
             'EAIDK_CANDIDATE_CONF': str(tmp / 'conf'), 'EAIDK_TEST_WATCHDOG': str(tmp / 'absent')})

    # Collect top-level keys without invoking system, network or device probes.
    for node in ast.parse(HEALTH.read_text()).body:
        if isinstance(node, ast.FunctionDef) and node.name.startswith('view_'):
            results[node.name] = [ast.literal_eval(k) for k in node.body[0].value.keys]

    encode = runpy.run_path(str(RAW))['raw_encode']
    image = tmp / 'raw.img'
    with image.open('xb') as disk:
        for lba, record in [(0x6400, encode(77, 0, 0)), (0x7800, encode(76, 1, 1))]:
            disk.seek(lba * 512)
            disk.write(record)
    opts = ['--backend', 'raw', '--raw-image', image.name, '--json']
    case('raw-implicit-backend', 2, py + [RAW, 'inspect', '--raw-image', image.name])
    for name, verb, rc, extra in [('before', 'inspect', 0, ['--strict']), ('normalize', 'clear', 0, []),
                                  ('arm', 'arm', 0, ['--label', 'fixture']), ('repeat', 'arm', 1, []),
                                  ('simulate', 'simulate', 0, ['--boots', '2']), ('clear', 'clear', 0, [])]:
        case('raw-' + name, rc, py + [RAW, verb] + opts + extra, decode=not rc)
    if results['raw-normalize']['stdout']['sequence'] != 78:
        raise RuntimeError('stale armed normalization failed')
    with image.open('r+b') as disk:
        disk.seek(0x6400 * 512)
        disk.write(b'!')
    case('raw-degraded', 2, py + [RAW, 'inspect', '--strict'] + opts, decode=True)
    case('raw-degraded-mutation', 1, py + [RAW, 'arm'] + opts)
    return results


if __name__ == '__main__':
    if os.geteuid() == 0:
        sys.exit('requires an unprivileged Linux user')
    with tempfile.TemporaryDirectory(dir='/tmp') as directory:
        snapshot = json.dumps(observe(Path(directory)), sort_keys=True, indent=2) + '\n'
        sys.stdout.write(snapshot)
        if hashlib.sha256(snapshot.encode()).hexdigest() != (
                '27e4b5f470783c26ee3eedc33fb3f4470ae0d1c07e8fa349c92e1dc5e6a5cbc2'):
            sys.exit('legacy observations differ from 839937c; review the JSON diff')
