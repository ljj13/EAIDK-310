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


def check(view):
    expected = legacy['VIEWS'][view]()
    actual = json.loads(subprocess.check_output([*sys.argv[1:], root, view], timeout=8,
                                               input=json.dumps(responses).encode()))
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
    check('status')
    check('boot')
    join = os.path.join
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
