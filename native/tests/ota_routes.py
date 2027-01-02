"""Generate firmware successors independently using the old Python codec."""
import hashlib
import json
from pathlib import Path
import runpy
import subprocess


def exercise(test, root, state, uuid):
    encode = runpy.run_path(str(Path(__file__).resolve().parents[2]/'tests/reference/legacy-ota/eaidk-bootstate'))['raw_encode']
    assert state['state'] == 'ARMING'
    trial = encode(79, 0, 1) + encode(80, 1, 1)
    fallback = encode(81, 2, 1) + trial[512:]
    def sha(pair):
        return hashlib.sha256(pair).hexdigest()

    armed = trial[:512] + encode(78, 0, 0)
    for key, before, first, final in [
        ('cancel', armed, armed[:512]+encode(80,0,0), encode(81,0,0)+encode(80,0,0)),
        ('trial', trial, encode(81,0,0)+trial[512:], encode(81,0,0)+encode(82,0,0)),
        ('fallback', fallback, fallback[:512]+encode(82,0,0), encode(83,0,0)+encode(82,0,0)),
    ]:
        assert state['arm_successors'][key+'_clear'] == list(map(sha, (before, first, final)))
    for key, pair in [('trial', trial), ('fallback', fallback)]:
        assert state['arm_successors'][key] == hashlib.sha256(pair).hexdigest()
    marker = state['candidate_identity']['marker']
    stable = '6.18.55-eaidk310-wifi3'
    base = f'root=UUID={uuid} rootwait'
    cmd = f'{base} {marker}\n'
    cases, expected = [], []

    def add(result='unknown', pair=trial, **changes):
        case = dict(state=state, boot='next', kernel=state['release'], cmd=cmd, uuid=uuid, sectors=list(pair))
        cases.append(case | changes)
        expected.append(result)

    add('trial')
    add('trial', state=state | dict(state='ARMED'))
    add('trial', state=state | dict(state='HEALTHY', health_boot_id='next'))
    add('fallback', fallback, kernel=stable, cmd=base)
    add(pair=fallback, kernel=stable, cmd=cmd)
    add(pair=fallback, cmd=base)
    add(pair=trial[512:]+trial[:512])
    add(pair=encode(79, 0, 1)+encode(81, 1, 1))
    add(pair=encode(81, 0, 1)+encode(82, 1, 1))
    add(pair=trial[:-1]+bytes([trial[-1] ^ 1]))
    add(boot='fixture')
    add(kernel=stable)
    add(uuid=uuid[:-1]+'2')
    add(cmd=cmd.replace('rootwait', 'ro'))
    add(cmd=cmd.rstrip()+' debug')
    add(pair=fallback, kernel=stable, cmd=base+' debug')
    for key, pair, kernel, args in [('trial_clear', trial, state['release'], cmd),
                                    ('fallback_clear', fallback, stable, base)]:
        add(pair=pair, kernel=kernel, cmd=args, state=state | dict(arm_successors=state['arm_successors'] | {key:[]}))
    for arg in (base, cmd+marker, cmd+' --', cmd+' eaidk_ota_hang_test=1', cmd+' root=/dev/sda',
                cmd.replace(marker, 'prefix'+marker), cmd.replace(marker, marker+'0'), cmd.replace(uuid, uuid[:-1]+'2')):
        add(cmd=arg)
    for change in (dict(state='STAGED'), dict(state='HEALTHY', health_boot_id='other'),
                   dict(arm_candidate={}), dict(bundle_sha256='0'*64), dict(backend='none')):
        add(state=state | change)
    verified = state['candidate_identity'] | dict(stable_default='rockchip-kernel-'+state['release'])
    same = state | dict(candidate_identity=verified, arm_candidate=verified, known_good=True)
    def known(result='unknown', pair=trial, **changes):
        add(result, pair, **(dict(state=same, verified=verified) | changes))
    known('trial')
    known('trial', state=same | dict(state='ARMED'))
    known('trial', state=same | dict(state='HEALTHY', health_boot_id='next'))
    known('fallback', fallback, cmd=base+'\n')
    add(state=same)
    add(state={k:v for k,v in same.items() if k!='known_good'})
    known(state=state)
    known(state=same | dict(known_good=False))
    known(verified=verified | dict(conf_sha256='f'*64))
    known(boot=state['arm_boot_id'])
    known(kernel=stable)
    known(pair=armed)
    known(pair=trial[512:]+trial[:512])
    known(pair=fallback)
    known(pair=fallback, cmd=base+' debug')
    known(pair=fallback, cmd=base, kernel=stable)
    for arg in (base, cmd+marker, cmd+'debug', cmd.replace('rootwait','ro'), cmd.replace(marker,marker+'0')):
        known(cmd=arg)
    for key, pair, args in [('trial_clear',trial,cmd), ('fallback_clear',fallback,base)]:
        known(pair=pair, cmd=args, state=same | dict(arm_successors=state['arm_successors'] | {key:[]}))
    path = root/'routes.json'
    path.write_text(json.dumps(cases))
    actual = subprocess.check_output([*test, 'routes', path], text=True, timeout=15).splitlines()
    assert actual == expected, (actual, expected)
    print(f'{len(actual)} boot route checks passed')
