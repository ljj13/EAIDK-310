"""Compare the original Bash status function with native using one command transcript."""
import json
from pathlib import Path
import shlex
import subprocess
import sys

legacy = (Path(__file__).resolve().parents[2] / 'tools/wireguard/eaidk-wg').read_text()
function = legacy[legacy.index('IFACE='):legacy.index('cert_status()')]


def compare(mode):
    role = 'server' if mode.startswith('server') else 'board'
    offline = mode == 'absent'
    stamp = {'expired': 819, 'never': 0, 'future': 1001}.get(mode, 820)
    table = '660' if mode == 'prefix' else '66'
    rx = {'zero': 0, 'large': 2**64-1}.get(mode, 20)
    env = {'WG_PUBLIC_SSH_ENABLED': '0' if mode == 'server-disabled' else '1'}
    cmds = {}

    def add(key, output='', code=0):
        cmds[key] = [code, output+'\n' if output else '']

    add('date +%s', '1000')
    add('sha256sum /usr/local/bin/wstunnel', 'a'*64+'  /usr/local/bin/wstunnel')
    add('cat /sys/class/net/wg-eaidk/mtu', '1280')
    for unit in ['wg-quick@wg-eaidk.service', 'wg-eaidk-wstunnel.service', 'wg-eaidk-policy.timer',
                 'wg-eaidk-policy.service', 'wg-eaidk-firewall.service']:
        add('systemctl is-active '+unit, 'inactive' if offline else 'active', 3 if offline else 0)
        add('systemctl is-enabled '+unit, 'enabled')
    units = ['wg-quick@wg-eaidk.service', 'wg-eaidk-wstunnel.service']
    units += ['wg-eaidk-policy.service', 'wg-eaidk-policy.timer'] if role == 'board' else ['wg-eaidk-firewall.service']
    for action in ('is-active', 'is-enabled'):
        prefix = 'systemctl '+action+' '
        cmds[prefix+' '.join(units)] = [cmds[prefix+units[0]][0], ''.join(cmds[prefix+u][1] for u in units)]
    add('systemctl --failed --no-legend --plain', 'unit1\nunit2' if offline else '')
    add('ip link show dev wg-eaidk', code=int(offline))
    add('ip -o -4 addr show dev wg-eaidk', '2: wg-eaidk inet 10.66.0.2/24\n2: wg-eaidk inet 10.66.0.4/32')
    add('wg show wg-eaidk', code=int(offline))
    add('wg show wg-eaidk latest-handshakes', f'peer1\t{stamp}', int(offline))
    add('wg show wg-eaidk transfer', f'peer1\t{rx}\t30')
    add('wg show wg-eaidk allowed-ips', 'peer1\t0.0.0.0/0 ::/0\npeer2\t10.66.0.3/32')
    add('wg show wg-eaidk endpoints', 'peer1\t127.0.0.1:51819')
    add('nft list table inet wg_eaidk_policy', code=int(offline or mode == 'partial'))
    add('nft list tables', 'table inet other')
    add('ip rule show', '' if offline else f'100:\tfrom all fwmark 0x66 lookup {table}')
    add('ip route show table 66', '' if offline else 'default dev wg-eaidk scope link')
    add('ip -4 route show default', 'default via 192.0.2.1 dev eth0\ndefault dev eth1')
    add('nft list table inet wg_eaidk')
    add('sysctl -n net.ipv4.ip_forward', '1')
    add('ss -lnt sport = :2222', 'LISTEN')
    data = json.dumps(dict(role=role, env=env, commands=cmds))
    native = subprocess.run(sys.argv[1:], input=data, text=True, capture_output=True, timeout=10)
    assert native.returncode == 0 and 'peer1' not in native.stdout, native
    overrides = [f'ROLE={role}', 'WG_PUBLIC_SSH_ENABLED='+env['WG_PUBLIC_SSH_ENABLED']]
    for name in sorted({k.split()[0] for k in cmds}):
        overrides.append(name+'() { case "'+name+' $*" in')
        for key, (rc, output) in cmds.items():
            if key.split()[0] == name:
                overrides.append(f"{shlex.quote(key)}) printf '%s' {shlex.quote(output)}; return {rc} ;;")
        overrides.append('*) echo unexpected >&2; return 125 ;; esac; }')
    script = '\n'.join(['set -euo pipefail', *overrides, function, 'status'])
    old = subprocess.run(['/bin/bash', '-c', script], text=True, capture_output=True,
                         env={'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'}, timeout=10, check=True)
    if mode == 'future':
        assert 'fresh=true' in old.stdout and 'fresh=false' in native.stdout
    elif mode == 'prefix':
        assert 'rule=true' in old.stdout and 'rule=false' in native.stdout
    elif mode == 'large':
        assert 'fresh=false' in old.stdout and 'fresh=true' in native.stdout
    else:
        assert native.stdout == old.stdout, (mode, native.stdout, old.stdout)
    def probe(changes):
        payload = json.dumps(dict(role=role, env=env, commands=cmds | changes))
        result = subprocess.check_output(sys.argv[1:], input=payload, text=True, timeout=10)
        assert 'peer1' not in result and 'peer2' not in result
        return result
    if mode == 'active':
        batch = 'systemctl is-active '+' '.join(units)
        mixed = probe({batch: [0, 'active\nfailed\ninactive\nactive\n']})
        assert 'transport_service=failed/enabled' in mixed and 'policy_service=inactive/enabled timer=active/enabled' in mixed
        assert 'ipv4_egress_policy=active' not in mixed
        malformed = probe({batch: [0, 'active/bad\n'+'active\n'*3],
                           'systemctl is-active '+units[0]: [0, 'active/bad\n']})
        assert 'ipv4_egress_policy=active' not in malformed
        for rc, data in [(0, 'active\n'), (124, 'active\n'*4), (0, 'active\n'*5), (0, 'active\n'*3+'bad state\n')]:
            out = probe({batch: [rc, data], 'systemctl is-active '+units[0]: [3, 'failed\n']})
            assert 'wg_service=failed/enabled' in out and 'ipv4_egress_policy=active' not in out
        key = 'wg show wg-eaidk transfer'
        for row in ('peer2 1 2', 'peer1 1 2\npeer1 3 4', 'peer1 1 2 extra'):
            out = probe({key: [0, row]})
            assert 'fresh=false' in out and 'transfer_rx_bytes=0 transfer_tx_bytes=0' in out, out
        assert 'fresh=true' in probe({key: [0, 'peer2 0 0\npeer1 1 2']})
    if offline:
        for key in ('nft list table inet wg_eaidk_policy', 'ip rule show', 'ip route show table 66', 'nft list tables'):
            assert 'ipv4_egress_policy=transition-or-degraded' in probe({key: [124, '']})
        assert 'ipv4_egress_policy=transition-or-degraded' in probe({'nft list tables': [0, 'table inet wg_eaidk_policy']})


for case in ['active', 'absent', 'expired', 'never', 'partial', 'zero', 'server', 'server-disabled',
             'future', 'prefix', 'large']:
    compare(case)
print('8 exact status transcripts + 3 intentional regressions checked')
