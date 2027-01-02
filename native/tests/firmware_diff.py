"""EAIDK310_UBOOT_SRC=<pinned git> python3 -B native/tests/firmware_diff.py <raw-model>"""
import os
from pathlib import Path
import random
import runpy
import subprocess
import sys
import unittest

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / 'bootloader/u-boot-eaidk310/tests'))
import test_failsafe_raw_sandbox as firmware

legacy = runpy.run_path(str(root / 'tests/reference/legacy-ota/eaidk-bootstate'))
record = firmware.record
routes = ['STABLE', 'CANDIDATE', 'ALTBOOTCMD']


class Differential(firmware.RawSandboxStateMatrixTests):
    # Also run the original firmware tests against this very same binary.
    def test_shared_images(self):
        bad = firmware.corrupt(record(5))
        cases = [(record(77), record(76, 1, 1)), (record(77), record(78)),
                 (record(8), record(8, 0, 1)), (bad, bad),
                 (bad, record(9, 0, 1)), (bad, record(9, 1, 1)),
                 (record(0xffffffff, 0, 1), record(0xfffffffe)),
                 (record(0xfffffffe, 0, 1), record(1)),
                 (record(9, 0, 1)[:32] + bytes(480), record(7))]
        rng = random.Random(310)
        for i in range(24):
            n = rng.randrange(1, 0xfffffffe)
            armed = rng.randrange(2)
            pair = (record(n, rng.randrange(3) * armed, armed), record(n-1))
            cases.append(pair if i % 2 else pair[::-1])
        for a, b in cases:
            with self.subTest(a=a[9:16], b=b[9:16]):
                self.seed(a, b)
                reader = legacy['RawBootState'](self.image)
                try:
                    state = reader.read_state()
                finally:
                    reader.close()
                expected = legacy['raw_simulate_boot'](state, 1)
                route = ['bootcmd(stable)', 'bootcmd(candidate)', 'altbootcmd(stable)'].index(expected['route'])
                stored = expected['env']['bootcount_stored']
                model = subprocess.check_output([binary, self.image], timeout=10)
                header, sectors = model.split(b'\n', 1)
                self.assertEqual(list(map(int, header.split())), [state['selected'], route, stored,
                                                                  expected['env']['bootcount']])
                self.assert_pair(a, b)
                self.boot(routes[route], stored)
                self.assertEqual(self.sector(firmware.A) + self.sector(firmware.B), sectors)


if __name__ == '__main__':
    if not os.environ.get('EAIDK310_UBOOT_SRC') or sys.platform != 'linux':
        raise SystemExit('Linux and pinned U-Boot source required')
    binary = Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
