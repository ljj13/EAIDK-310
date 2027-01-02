#!/usr/bin/env python3
"""Audit only the Python reference. This is not a native parity score."""
import argparse
import ast
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
LEGACY = HERE.parents[1] / 'tests/reference/legacy-ota/eaidk-ota'
LOCK = HERE / 'ota-reference.json'

# Persistent effects, not transient files, locks, or stdout. Order matters.
INSTALL = 'boot-files modules candidate-menu STAGED history'
ARM = 'raw-arm ARMED history'
EFFECTS = {
    'inspect': '', 'verify': '', 'status': '', 'history': '', 'inventory': '',
    'audit': '', 'audit-offline': '', 'plan-install': '',
    'stage': 'staging STAGED history | FAILED history',
    'install-candidate': INSTALL, 'install-candidate-hang-test': INSTALL,
    'install-trial-feed': 'feeder unit enable', 'authorize-local': 'runtime-token',
    'try': ARM, 'arm': ARM, 'health': 'HEALTHY history',
    'commit': 'default-menu raw-clear COMMITTED history',
    'rollback': 'raw-clear ROLLED_BACK history',
    'prune-staging': 'staging-delete history',
    'prune-kernels': 'default-menu boot-delete modules-delete history',
}


def options(parser):
    result = {}
    for a in parser._actions:
        if a.dest in ('command', 'help'):
            continue
        key = ','.join(a.option_strings) or a.dest
        result[key] = dict(default=a.default, nargs=a.nargs, required=a.required,
                           choices=a.choices, type=a.type.__name__ if a.type else None)
    return result


def snapshot():
    ref = runpy.run_path(str(LEGACY))
    parser = ref['build_parser']()
    commands = next(a.choices for a in parser._actions if isinstance(a, argparse._SubParsersAction))
    source = LEGACY.read_text(encoding='utf-8')
    functions = {n.name: n for n in ast.parse(source).body if isinstance(n, ast.FunctionDef)}
    dispatch = next(n.value for n in functions['main'].body if isinstance(n, ast.Assign)
                    and ast.unparse(n.targets[0]) == 'handlers')
    handlers = {k.value: v.id for k, v in zip(dispatch.keys, dispatch.values)}
    if commands.keys() != handlers.keys() or handlers.keys() != EFFECTS.keys():
        raise ValueError('unclassified CLI or dispatch drift')
    gates = {}
    for owner, hook in [('verify_bundle', 'check'), ('prearm_contract', 'add'),
                        ('cmd_health', 'crit'), ('cmd_health', 'remote_check')]:
        calls = sorted((n for n in ast.walk(functions[owner]) if isinstance(n, ast.Call)
                        and ast.unparse(n.func) == hook), key=lambda n: n.lineno)
        names = []
        for call in calls:
            arg = call.args[0]
            for name in (['mount/', 'mount/boot'] if ast.unparse(arg) == "f'mount{mnt}'"
                         else [ast.literal_eval(arg)]):
                if name not in names:
                    names.append(name)
        gates[hook] = names
    gates['arm_extra'] = [ast.literal_eval(n.args[0].elts[0])
                          for n in ast.walk(functions['cmd_try']) if isinstance(n, ast.Call)
                          and ast.unparse(n.func) == 'checks.append']
    return dict(sha256_lf=hashlib.sha256(source.encode()).hexdigest(),
                globals=options(parser), states=ref['STATES'], ttl=ref['AUTH_TTL_SECONDS'],
                ttys=ref['LOCAL_TTYS'], exits={k: v for k, v in ref.items() if k.startswith('EXIT_')},
                commands={k: dict(handler=handlers[k], options=options(p), effects=EFFECTS[k].split())
                          for k, p in commands.items()}, gates=gates)


def probe():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        state = root / 'state'
        state.mkdir()
        cmd = [sys.executable, '-B', str(LEGACY), '--json', '--state-dir', str(state),
               '--boot-dir', str(root / 'boot'), '--modules-dir', str(root / 'modules'),
               '--config-dir', str(root / 'etc'), '--run-dir', str(root / 'run'),
               '--raw-device', str(root / 'absent.img'), '--backend', 'none']
        cases = [('status', 0), ('history', 0), ('inventory', 1), ('audit', 1),
                 ('try', 4), ('arm', 4), ('rollback', 4), ('commit', 5),
                 ('authorize-local', 3), ('authorize-local --candidate x', 1),
                 ('install-candidate', 3), ('install-candidate-hang-test', 3),
                 ('prune-staging --keep -1', 1), ('prune-staging', 0),
                 ('plan-install absent', 1), ('stage absent', 1), ('retire', 2)]
        for args, expected in cases:
            r = subprocess.run(cmd + args.split(), cwd=root, stdin=subprocess.DEVNULL,
                               capture_output=True, text=True, timeout=10)
            if r.returncode != expected:
                raise ValueError((args, r.returncode, r.stderr))
            if args == 'status':
                s = json.loads(r.stdout)
                if s['state'] != 'IDLE' or s['backend_available'] or s['bootstate'] is not None:
                    raise ValueError(s)
            if args == 'history' and json.loads(r.stdout) != []:
                raise ValueError(r.stdout)
        if [p for p in root.rglob('*') if p.is_file() and p != state/'locks/eaidk-ota.lock']:
            raise ValueError('unexpected persistent mutation')
        print('legacy offline CLI probes:', len(cases))


if __name__ == '__main__':
    for key in ('EAIDK_OTA_STATE', 'EAIDK_OTA_MODULES', 'EAIDK_OTA_BOOT', 'EAIDK_OTA_JSON'):
        os.environ.pop(key, None)
    data = snapshot()
    if sys.argv[1:] == ['--emit']:
        print(json.dumps(data, indent=2, sort_keys=True))
    elif sys.argv[1:] or json.loads(json.dumps(data)) != json.loads(LOCK.read_text()):
        sys.exit('reference changed; review --emit before updating the lock')
    else:
        print('commands:', len(data['commands']), 'globals:', len(data['globals']),
              'gate names:', {k: len(v) for k, v in data['gates'].items()})
        probe()
