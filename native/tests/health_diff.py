"""Run legacy functions and native collectors against the same isolated input."""
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
from unittest.mock import patch

legacy = runpy.run_path(str(Path(__file__).resolve().parents[2] / 'tools/eaidk-health'))
scope = legacy['view_status'].__globals__
responses = {}
scope['run_cmd'] = lambda argv, **kw: responses.get(' '.join(argv), (127, ''))
scope['_is_root'] = lambda: False


def put(path, value):
    file = root / path
    file.parent.mkdir(parents=True, exist_ok=True)
    file.write_text(value + '\n')


def collect(view):
    return json.loads(subprocess.check_output([*sys.argv[1:], root, view], timeout=8,
                                               input=json.dumps(responses).encode()))


failed = 'systemctl list-units --failed --no-legend --plain'
running = 'systemctl list-units --type=service --state=running --no-legend --plain'
combined = 'systemctl list-units --state=running,failed --full --no-legend --plain'


def check(view):
    expected = legacy['VIEWS'][view]()
    actual = collect(view)
    if view == 'usb' and (root/'sys/class/regulator/r0/name').exists():
        state = root/'sys/class/regulator/r0/state'
        if not state.exists() or not state.read_text().strip():
            assert expected['usb']['vbus_power']['state'] == ('' if state.exists() else 'enabled')
            expected['usb']['vbus_power']['state'] = None
    # Legacy conflates unavailable systemd with a successful empty query.
    if 'failed_units' in expected and failed not in responses:
        assert expected['failed_units'] == {'count': 0, 'units': []}
        expected['failed_units']['count'] = None
    if 'running_services' in expected and running not in responses:
        assert expected['running_services'] == 0
        expected['running_services'] = None
    for obj in (expected, actual):
        assert obj.pop('collected_at').endswith('Z')
    if 'identity' in actual:
        # Compare target uname, not the host architecture seen by Python.
        assert actual['identity']['arch'] == ('aarch64' if len(sys.argv)>2 else os.uname().machine)
        expected['identity']['arch'] = actual['identity']['arch']
    if 'cpu' in expected:
        expected['cpu']['cpufreq_policy'] = expected['cpu']['cpufreq_policy'].removeprefix(str(root))
    if json.dumps(expected, sort_keys=True) != json.dumps(actual, sort_keys=True):
        raise AssertionError([(key, expected.get(key), actual.get(key)) for key in expected.keys() | actual.keys()
                              if json.dumps(expected.get(key), sort_keys=True) != json.dumps(actual.get(key), sort_keys=True)])


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for k in ('PROC','SYS','VAR','ETC','RUN'):
        scope[k] = str(root / k.lower())
    with patch.dict(responses, {'systemctl failed --no-legend --plain': (1, ''),
                                failed: (0, 'a.service loaded failed failed A'),
                                combined: (0, 'a.service loaded failed failed A')}):
        assert collect('status')['failed_units'] == {'count': 1, 'units': ['a.service']}
        responses[combined] = (0, 'x.socket loaded active running socket\n'
                                  'b.mount loaded failed failed mount\n'
                                  'c.service loaded active running worker\n')
        result = collect('status')
        assert result['failed_units'] == {'count': 1, 'units': ['b.mount']}
        assert result['running_services'] == 1
        responses[failed] = responses[combined] = (0, '')
        assert collect('status')['failed_units'] == {'count': 0, 'units': []}
        for rc in (0, 1, 124):
            responses[combined] = responses[failed] = responses[running] = (rc, 'partial.service loaded')
            result = collect('status')
            assert result['failed_units'] == {'count': None, 'units': []}
            assert result['running_services'] is None
    check('status')
    check('boot')
    check('storage')
    join = os.path.join
    with patch.dict(os.environ, EAIDK_HEALTH_V6_PROBE='https://v6.invalid/', EAIDK_HEALTH_V4_PROBE='http://v4.invalid/'):
        check('network')
        put('sys/class/net/end0/speed','100')
        put('sys/class/net/end0/duplex','full')
        put('sys/class/net/end0/driver','Unknown!')
        put('sys/class/net/end0/operstate','up')
        put('etc/resolv.conf','# test\nnameserver  192.0.2.1\nnameserver 2001:db8::1')
        responses.update({
            'ip -br addr': (0,'lo UNKNOWN\nend0 UP 192.0.2.2/24 2001:db8::2/64\neth1 DOWN\n?'),
            'ip route show default': (0,'default via 192.0.2.1 dev end0\n\n'),
            'tailscale version': (0,'1.2.3\n  details'),
            'tailscale status --json': (0,json.dumps(dict(BackendState='Running',Self=dict(Online=True,TailscaleIPs=['192.0.2.3']),
                ControlHealth=dict(reachable=False),Health=['warning'],Peer={'a':dict(Online=True),'b':dict(Online=False)}))),
            'nft list ruleset': (0,'table inet t {\n}\ntable ip t2 {\n}\n'),
        })
        for flag,url,rc in [('-6','https://v6.invalid/',0),('-4','http://v4.invalid/',28)]:
            args=flag+' -s -o /dev/null -m 8 -w %{http_code} '
            responses['curl '+args+url]=responses['curl -q -g '+args+'-- '+url]=(rc,'403')
        proxy=' -s -o /dev/null -m 5 -x http://127.0.0.1:7890 -w %{http_code} https://www.google.com/generate_204'
        responses['curl'+proxy]=responses['curl -q'+proxy]=(0,'204')
        check('network')
        responses['tailscale status --json']=(0,'{')
        responses['nft list ruleset']=(1,'permission denied')
        check('network')
    def isolated_join(base, *parts):
        return join(str(root / 'lib') if base == '/lib' else base, *parts)
    with patch('os.path.join', isolated_join):
        check('usb')
        platform_dir = root / 'sys/bus/platform/devices'
        for name, driver in [('ff600000.usb','dwc3'),('xhci-hcd.0.auto','xhci-hcd')]:
            (platform_dir/name).mkdir(parents=True)
            (platform_dir/name/'driver').symlink_to('../../drivers/'+driver)
        put('sys/bus/platform/devices/ff600000.usb/of_node/dr_mode','host\0')
        put('sys/class/regulator/r0/name','vcc_host_5v')
        bus = 'sys/bus/usb/devices/'
        put(bus+'usb2/speed','5000')
        put(bus+'usb2/2-0:1.0/usb2-port1/usb3_lpm_permit','u1_u2')
        put(bus+'1-1/idVendor','05e3')
        put(bus+'1-1/idProduct','0608')
        check('usb')
        put('lib/modules/test/kernel/drivers/usb/storage/uas.ko.zst','fixture')
        (root/'sys/bus/usb/drivers/usb-storage').mkdir(parents=True)
        put(bus+'1-2/idVendor','abcd')
        put(bus+'1-2/speed','1.5')
        check('usb')
        for state in ('', 'disabled', 'enabled'):
            put('sys/class/regulator/r0/state', state)
            check('usb')
            assert collect('usb')['usb']['vbus_power']['state'] == (state or None)
    put('etc/hostname', 'lab')
    put('proc/sys/kernel/random/boot_id', 'test')
    put('proc/uptime', '90.36 20.1')
    put('proc/loadavg', '1.10 1.23 0.20 1/77')
    put('proc/cpuinfo', 'model name : Cortex-A53')
    put('proc/meminfo', 'MemTotal: 8192 kB\nSwapCached: 123 kB\nMemFree: 5 kB')
    pol = 'sys/devices/system/cpu/cpu0/cpufreq/'
    put(pol+'scaling_governor', 'schedutil')
    put(pol+'scaling_cur_freq', '816000')
    put(pol+'scaling_available_frequencies', '408000 816000')
    put('sys/block/zram0/disksize', '1048576')
    put('sys/block/zram0/mm_stat', '100 30 50 20 0')
    put('sys/block/zram0/comp_algorithm', 'lzo [lz4]')
    put('sys/block/zram0/max_comp_streams', '4')
    put('sys/class/thermal/thermal_zone0/temp', '41823')
    put('sys/class/thermal/thermal_zone0/type', 'cpu')
    put('sys/class/watchdog/watchdog0/timeout', '28')
    put('sys/class/watchdog/watchdog0/state', 'inactive')
    state = 'var/lib/eaidk-ota/state.json'
    put(state, json.dumps(dict(backend='raw',stage='COMMITTED',bootstate=dict(action='clear',bootcount=0,upgrade_available=0))))
    responses.update({
        'df -k / /boot': (0,'Disk\n/dev/a 20 10 10 50% /\n/dev/b 10 4 6 40% /boot'),
        'systemctl failed --no-legend --plain': (1,'test.service loaded failed'),
        failed: (0,'test.service loaded failed'),
        combined: (0,'test.service loaded failed failed X\na.service loaded active running A\nb.service loaded active running B\n'),
        'systemctl list-units --type=service --state=running --no-legend --plain': (0,'a\nb\n'),
        'systemctl is-active eaidk-ota-trial-feed': (3,''),
        'systemd-analyze': (0,'Startup finished in 3.17s (kernel) + 1.234s (initrd) + 7s (userspace)'),
        'systemd-analyze time --quiet': (0,'firmware setup = 1.1s'),
        'systemd-analyze critical-chain --quiet multi-user.target': (0,'multi-user.target\n  dep'),
        'journalctl --list-boots --no-pager -q --boot=-1': (0,'-1 abc Mon — Tue'),
        'journalctl --boot=-1 -n 12 --no-pager -q --output=short-iso': (0,'stop\nreboot'),
        'journalctl --boot=-1 -q --no-pager -n 1 --output=cat -k -g Linux version': (0,'Linux version 6.18.55 test'),
    })
    check('status')
    check('boot')
    put('sys/block/zram0/mm_stat','100 0 0 0')
    put('proc/uptime','unknown')
    put(pol+'scaling_available_frequencies','100 x')
    put(state,'{')
    responses['systemd-analyze'] = (0,'Startup finished in 3s (kernel) + 7s (userspace) = 10s')
    check('status')
    check('boot')
    dev = 'sys/class/mmc_host/mmc2/mmc2:0001/'
    for k,v in dict(pre_eol_info='01', life_time='01 01', name='test', cid='1234').items():
        put(dev+k,v)
    put('sys/block/mmcblk2/size','65536')
    (root/'sys/block/mmcblk2/device').symlink_to(root/dev)
    put('etc/systemd/journald.conf','[Journal]\n#Ignored=yes\nStorage=auto')
    put('etc/systemd/journald.conf.d/01.conf','Storage = volatile')
    put('etc/systemd/journald.conf.d/02.conf','Storage=persistent\nSystemMaxUse=16M')
    put('var/log/journal/test','data')
    responses.update({
        'mmc extcsd read /dev/mmcblk2': (0, 'PeakWriteTime: 20 ms\nCache Size [CACHE_SIZE] is 512 KiB\n'
            'Secure Removal Type [S]: 0x00\nPre EOL information [P]: 01\nLife Time Estimation A [A]: 01\n'
            'Life Time Estimation B [B]: 02\nSector Count [SEC_COUNT: 0x10000]'),
        'du -sk '+str(root/'var/log'): (0,'32 /var/log'),
        'du -sk '+str(root/'var/log/journal'): (1,'12 /var/log/journal'),
        'journalctl --disk-usage': (0,'Archived and active journals take up 1.5 MiB in the file system.'),
        'systemctl is-enabled fstrim.timer': (1,'disabled'),
        'journalctl -u fstrim.service --no-pager -q -n 3 --output=short-iso': (0,'first\nlast\n'),
    })
    check('storage')
    responses['mmc extcsd read /dev/mmcblk2'] = (0,'Sector Count [SEC_COUNT: malformed]')
    responses['journalctl --disk-usage'] = (0,'take up 0B')
    check('storage')
    # Do not copy legacy glob-order dependence when boot0 has the same parent.
    put('sys/block/mmcblk2boot0/size','8')
    (root/'sys/block/mmcblk2boot0/device').symlink_to(root/dev)
    actual = json.loads(subprocess.check_output([*sys.argv[1:],root,'storage'],timeout=8,input=b'{}'))
    assert actual['emmc_sysfs']['block_dev']=='/dev/mmcblk2' and actual['emmc_sysfs']['sectors']==65536
    responses.clear()
    scope['_is_root'] = lambda: responses.get('_root',False)
    with patch('time.time',return_value=1000), patch.dict(os.environ,EAIDK_HEALTH_WG_IFACE='wg-test',
            EAIDK_HEALTH_WG_MARK='0x66',EAIDK_HEALTH_WG_TABLE='66',EAIDK_HEALTH_WG_MAX_AGE='bad'):
        check('wireguard')
        responses['wg show wg-test public-key']=(1,'')
        check('wireguard')
        responses.update({'_root':True,'nft list table inet wg_eaidk_policy':(1,''),
            'nft list tables':(0,'table inet other'), 'ip route show table wgexit':(0,''),
            'ip rule show':(0,'10: from all fwmark 0x80000 lookup 52'),
            '/usr/local/sbin/eaidk-wg diagnose':(1,'strict_process=yes\ntls_live=no\ntcp_2= a=b\ntcp_x=ignore\nextra=ignore')})
        check('wireguard')
        for key in ('ip rule show','ip route show table wgexit','nft list table inet wg_eaidk_policy','nft list tables'):
            with patch.dict(responses,{key:(124,'')}):
                assert collect('wireguard')['wireguard']['egress']['state']=='degraded-or-unknown', key
        put('sys/class/net/wg-test/mtu','1280')
        responses.update({
            'systemctl is-active wg-quick@wg-test.service':(0,'active'),
            'systemctl is-enabled wg-eaidk-policy.timer':(0,'enabled'),
            'ip -o -4 addr show dev wg-test':(0,'3: wg-test inet 192.0.2.3/32'),
            'wg show wg-test public-key':(0,'server'), 'wg show wg-test listen-port':(0,'12345'),
            'wg show wg-test latest-handshakes':(0,'a 820\nb 0\nc 819\nd 1001\nbad not-a-number'),
            'wg show wg-test transfer':(0,'b 0 0\na 18446744073709551615 4\nc 2 3\nd 0 4'),
            'wg show wg-test endpoints':(0,'a [2001:db8::1]:443\ne (none)'),
            'wg show wg-test allowed-ips':(0,'a 0.0.0.0/0,::/0'),
            'wg show wg-test persistent-keepalive':(0,'a 25\nb off'),
            'ip rule show':(0,'100: from all fwmark 0x66 lookup 66'),
            'ip route show table wgexit':(0,'default dev wg-test scope link'),
            'ip -4 route show default':(0,'default via 192.0.2.1'),
            'nft list table inet wg_eaidk_policy':(0,''),
        })
        check('wireguard')
        with patch.dict(responses,{'wg show wg-test transfer':(0,'d 2 4')}):
            wg=collect('wireguard')['wireguard']
            assert not any(p['fresh'] for p in wg['peers']) and wg['egress']['state']=='degraded-or-unknown'
        os.environ['EAIDK_HEALTH_WG_MAX_AGE']='179'
        check('wireguard')
        os.environ['EAIDK_HEALTH_WG_MAX_AGE']='180'
        responses['ip route show table wgexit']=(0,'default dev wg-test2')
        result=json.loads(subprocess.check_output([*sys.argv[1:],root,'wireguard'],timeout=8,input=json.dumps(responses).encode()))
        assert result['wireguard']['egress']['state']=='degraded-or-unknown'
