"""Run real U-Boot autoboot against a private 16 MiB host image on Linux/WSL.

Set EAIDK310_UBOOT_SRC to the pinned local Git checkout.  Rebuild once per
suite; a configured build or runtime failure is an error, never a skip.
Only the interface and boot destinations are simulated, not the RAW driver.
"""
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

PROJECT = Path(__file__).resolve().parents[1]
SOURCE = os.environ.get('EAIDK310_UBOOT_SRC')
A, B, DIAG = 0x6400, 0x7800, 0x6C00
EMPTY = bytes(512)
FRAGMENT = '''
CONFIG_BOOTCOUNT_LIMIT=y
CONFIG_BOOTCOUNT_EAIDK310_RAW=y
CONFIG_SYS_BOOTCOUNT_RAW_INTERFACE="host"
CONFIG_SYS_BOOTCOUNT_RAW_DEVID="0"
CONFIG_SYS_BOOTCOUNT_RAW_LBA_A=0x6400
CONFIG_SYS_BOOTCOUNT_RAW_LBA_B=0x7800
CONFIG_SYS_BOOTCOUNT_RAW_LBA_DIAG=0x6C00
CONFIG_SYS_BOOTCOUNT_RAW_DIAG=y
CONFIG_BOOTCOUNT_BOOTLIMIT=1
CONFIG_CMD_SYSBOOT=y
CONFIG_CMD_HOST=y
CONFIG_CMD_EXT4=y
CONFIG_SYS_BOOTCOUNT_TRIAL_WDT_TIMEOUT_MS=30000
CONFIG_WATCHDOG=y
CONFIG_WATCHDOG_AUTOSTART=n
CONFIG_WDT=y
CONFIG_WDT_SANDBOX=y
CONFIG_CMD_WDT=y
CONFIG_USE_BOOTCOMMAND=y
CONFIG_BOOTCOMMAND="if test ${upgrade_available} -eq 1 -a ${bootcount_stored} -eq 1; then echo BF_CANDIDATE; else echo BF_STABLE; fi"
CONFIG_USE_PREBOOT=y
CONFIG_PREBOOT="host bind 0 boot.img; setenv altbootcmd echo BF_ALTBOOTCMD"
CONFIG_BOOTDELAY=-2
# CONFIG_SANDBOX_SDL is not set
# CONFIG_TOOLS_MKEFICAPSULE is not set
'''


def record(seq, count=0, armed=0, version=1):
    buf = bytearray(512)
    struct.pack_into('<8sBBBBI', buf, 0, b'EA310BS1', version, count, armed, 0, seq)
    struct.pack_into('<I', buf, 508, zlib.crc32(buf[:508]))
    return bytes(buf)


def corrupt(data):
    return data[:-1] + bytes([data[-1] ^ 1])


@unittest.skipUnless(sys.platform == 'linux' and SOURCE,
                     'set EAIDK310_UBOOT_SRC in Linux or WSL')
class RawSandboxStateMatrixTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = tempfile.TemporaryDirectory(prefix='eaidk310-raw-test-')
        cls.addClassCleanup(root.cleanup)
        cls.root = Path(root.name)
        tree = cls.root / 'src'
        build = cls.root / 'build'
        cls.binary = build / 'u-boot'
        pin = json.loads((PROJECT / 'source-lock.json').read_text())['commit']

        def run(*cmd):
            result = subprocess.run(cmd, cwd=cls.root, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True, timeout=1800)
            if result.returncode:
                errors = [line for line in result.stdout.splitlines()
                          if 'error:' in line.lower() or '***' in line or 'undefined reference' in line]
                detail = '\n'.join(errors[:16])
                raise RuntimeError(f'{cmd}: {detail}\n{result.stdout[-1200:]}')

        run('git', 'clone', '--no-hardlinks', '--no-checkout', '--',
            str(Path(SOURCE).expanduser().resolve()), str(tree))
        run('git', '-C', tree, 'checkout', '--detach', pin)
        for name in ('0001-arm-dts-add-eaidk310-variants.patch',
                     '0002-failsafe-stable-env.patch',
                     '0003-failsafe-raw-bootstate.patch', '0004-trial-watchdog.patch'):
            run('git', '-C', tree, 'apply', PROJECT / 'patches' / name)
        make = ('make', '-C', tree, f'O={build}')
        run(*make, 'sandbox_defconfig')
        with (build / '.config').open('a') as f:
            f.write(FRAGMENT)
        run(*make, 'olddefconfig')
        # Binutils 2.47 honors --target for input too. The input is ELF,
        # not EFI: specify only the output format; keep EFI apps enabled.
        efi = ('EFI_TARGET=--output-target=efi-app-x86_64',) if os.uname().machine == 'x86_64' else ()
        run(*make, '-j8', 'KCFLAGS=-fno-stack-protector', *efi, 'u-boot', 'dtbs')
        cls.dtb = build / 'arch/sandbox/dts/test.dtb'  # includes sandbox,wdt
        config = (build / '.config').read_text().splitlines()
        for item in ('CONFIG_BOOTCOUNT_EAIDK310_RAW=y', 'CONFIG_CMD_SYSBOOT=y',
                     'CONFIG_WDT_SANDBOX=y', 'CONFIG_SYS_BOOTCOUNT_RAW_INTERFACE="host"'):
            if item not in config:
                raise AssertionError(f'missing {item}')

    def setUp(self):
        work = tempfile.TemporaryDirectory(dir=self.root)
        self.addCleanup(work.cleanup)
        self.image = Path(work.name) / 'boot.img'

    def seed(self, a=EMPTY, b=EMPTY):
        with self.image.open('wb') as f:
            f.truncate(16 << 20)
            for lba, payload in ((A, a), (B, b)):
                f.seek(512 * lba)
                f.write(payload)

    def sector(self, lba):
        with self.image.open('rb') as f:
            f.seek(512 * lba)
            return f.read(512)

    def boot(self, route, stored=0, probes='', pass_fds=()):
        result = subprocess.run([self.binary, '-d', self.dtb], cwd=self.image.parent, text=True,
                                input='\necho STORED=${bootcount_stored}\n' + probes + '\npoweroff\n',
                                capture_output=True, timeout=60, pass_fds=pass_fds)
        out = result.stdout
        self.assertEqual(result.returncode, 0, out + result.stderr)
        self.assertEqual([s.strip() for s in out.splitlines() if s.startswith('BF_')],
                         ['BF_' + route], out)
        self.assertIn(f'STORED={stored}', out)
        if route == 'CANDIDATE':
            self.assertRegex(out, r'trial watchdog via .* \(30000 ms\) rc=0')
        else:
            self.assertNotIn('trial watchdog via', out)
        return out

    def assert_pair(self, a, b):
        self.assertEqual(self.sector(A), a)
        self.assertEqual(self.sector(B), b)

    def test_trial_then_watchdog_reset_rolls_back(self):
        self.seed(record(1, 0, 1))
        self.boot('CANDIDATE', 1)
        self.assert_pair(record(1, 0, 1), record(2, 1, 1))
        self.boot('ALTBOOTCMD', 1)
        self.assert_pair(record(3, 2, 1), record(2, 1, 1))

    def test_committed_overrides_armed_and_does_not_update_state(self):
        a, b = record(77), record(76, 1, 1)
        self.seed(a, b)
        self.boot('STABLE')
        self.assert_pair(a, b)
        diag = self.sector(DIAG)
        self.assertEqual(diag[:8], b'EA310BDG')
        self.assertEqual(struct.unpack_from('<I', diag, 508)[0], zlib.crc32(diag[:508]))

    def test_ext4_menu_read_survives_without_fs_bootcount(self):
        # Separate host disk: no filesystem on the RAW image or vice versa.
        work = self.image.parent
        menu = work / 'files/extlinux'
        menu.mkdir(parents=True)
        data = b'DEFAULT stable\nLABEL stable\nLINUX /Image\n'
        (menu / 'extlinux.conf').write_bytes(data)
        subprocess.run(['mkfs.ext4', '-q', '-F', '-d', 'files', 'menu.img', '16M'],
                       check=True, cwd=work, capture_output=True)
        a, b = record(12), record(13)
        self.seed(a, b)
        out = self.boot('STABLE', probes='host bind 1 menu.img\n'
                        'ext4load host 1:0 1000000 /extlinux/extlinux.conf\n'
                        'crc32 1000000 ${filesize}')
        self.assertIn(f'{len(data)} bytes read', out)
        self.assertIn(f'{zlib.crc32(data):08x}', out.lower())
        self.assert_pair(a, b)

    def test_redundant_commit_survives_either_record_loss(self):
        a, b = record(77), record(78)
        for pair in ((a, corrupt(b)), (corrupt(a), b)):
            with self.subTest(pair=pair[0][-1]):
                self.seed(*pair)
                self.boot('STABLE')
                self.assert_pair(*pair)

    def test_signed_sequence_delta_matches_firmware(self):
        # Existing driver uses signed (B-A), not Python's max().
        self.seed(record(1), record(0xfffffffe, 0, 1))
        self.boot('STABLE')
        self.assert_pair(record(1), record(0xfffffffe, 0, 1))

    def test_blank(self):
        self.seed()
        self.boot('STABLE')
        self.assert_pair(EMPTY, EMPTY)

    def test_both_random(self):
        a, b = bytes(range(256)) * 2, bytes(reversed(range(256))) * 2
        self.seed(a, b)
        self.boot('STABLE')
        self.assert_pair(a, b)

    def test_bad_crc_and_unsupported_version(self):
        a, b = corrupt(record(12, 0, 1)), record(13, 0, 1, version=2)
        self.seed(a, b)
        self.boot('STABLE')
        self.assert_pair(a, b)

    def test_torn_arm_leaves_committed(self):
        a = record(44)
        b = record(45, 0, 1)[:16] + record(43)[16:]
        self.seed(a, b)
        self.boot('STABLE')
        self.assert_pair(a, b)

    def test_equal_sequence_conflict(self):
        a, b = record(6, 1, 1), record(6)
        self.seed(a, b)
        self.assertIn('sequence conflict', self.boot('STABLE'))
        self.assert_pair(a, b)

    def test_exhausted_sequence_refuses_store(self):
        a, b = record(0xffffffff, 0, 1), record(0xfffffffe)
        self.seed(a, b)
        self.assertIn('sequence exhausted', self.boot('STABLE'))
        self.assert_pair(a, b)

    def test_missing_device(self):
        self.assertIn('device not found', self.boot('STABLE'))

    def test_store_failure_prevents_trial_even_as_root(self):
        # chmod alone does not deny writes to privileged CI runners. A sealed
        # memfd allows host bind and reads, but rejects the actual blk_dwrite.
        import fcntl
        fd = os.memfd_create('private-raw-fixture', os.MFD_ALLOW_SEALING)
        self.addCleanup(os.close, fd)
        self.image.symlink_to(f'/proc/self/fd/{fd}')
        pair = record(20, 0, 1), record(19)
        self.seed(*pair)
        fcntl.fcntl(fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_WRITE)
        out = self.boot('STABLE', pass_fds=(fd,))
        self.assertIn('bootcount-raw: write error', out)
        self.assert_pair(*pair)

    def test_truncated_device_refuses_trial_even_when_a_armed(self):
        a = record(70, 0, 1)
        self.seed(a)
        os.truncate(self.image, B * 512)
        self.assertIn('read error', self.boot('STABLE'))
        self.assertEqual(self.sector(A), a)
        self.assertEqual(self.image.stat().st_size, B * 512)

    def test_stale_unspent_arm_can_reactivate_after_losing_commit(self):
        # Characterize existing ABI, NOT a safety guarantee. No tombstone
        # survives; a valid 0/1 is indistinguishable from a fresh trial.
        b = record(76, 0, 1)
        self.seed(record(77), b)
        self.boot('STABLE')
        self.assert_pair(record(77), b)
        self.seed(corrupt(record(77)), b)
        self.boot('CANDIDATE', 1)
        self.assert_pair(record(77, 1, 1), b)
        self.boot('ALTBOOTCMD', 1)
        self.assert_pair(record(77, 1, 1), record(78, 2, 1))

    def test_stale_spent_arm_exceeds_limit_after_losing_commit(self):
        b = record(76, 1, 1)
        self.seed(corrupt(record(77)), b)
        self.boot('ALTBOOTCMD', 1)
        self.assert_pair(record(77, 2, 1), b)


if __name__ == '__main__':
    unittest.main()
