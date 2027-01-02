"""Execute the installed-format operator against sparse files, never real disks."""
import importlib.machinery
import importlib.util
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

TOOL = Path(__file__).resolve().parents[1] / 'eaidk-bootstate'
A, B, DIAG = (n * 512 for n in (0x6400, 0x7800, 0x6C00))


@unittest.skipUnless(sys.platform.startswith('linux'), 'Linux flock and sector I/O')
class BootstateFaults(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        loader = importlib.machinery.SourceFileLoader('bootstate', str(TOOL))
        global bs
        bs = importlib.util.module_from_spec(importlib.util.spec_from_loader(loader.name, loader))
        loader.exec_module(bs)

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.path = Path(work.name) / 'device'
        with self.path.open('wb') as f:
            f.truncate(16 << 20)
        self.put(DIAG, b'!' * 512)
        self.put(A, bs.raw_encode(10, 0, 0))
        self.put(B, bs.raw_encode(9, 0, 0))
        self.raw = bs.RawBootState(self.path, writable=True)
        self.addCleanup(self.raw.close)

    def put(self, offset, data):
        with self.path.open('r+b') as f:
            f.seek(offset)
            f.write(data)

    def pair(self):
        return tuple(os.pread(self.raw.fd, 512, pos) for pos in (A, B))

    def test_wire_bytes_and_rotation(self):
        a, _ = self.pair()
        self.raw.arm(b'candidate')
        payload = struct.pack('<8sBBBBI16s476x', b'EA310BS1', 1, 0, 1, 0, 11, b'candidate')
        self.assertEqual(self.pair(), (a, payload + struct.pack('<I', zlib.crc32(payload))))
        self.raw.clear()
        self.assertEqual(self.pair(), (bs.raw_encode(12, 0, 0), bs.raw_encode(13, 0, 0)))
        self.assertEqual(os.pread(self.raw.fd, 512, DIAG), b'!' * 512)

    def test_double_arm(self):
        self.raw.arm()
        before = self.pair()
        with self.assertRaisesRegex(bs.RawFormatError, 'already armed'):
            self.raw.arm()
        self.assertEqual(before, self.pair())

    def test_unusable_pairs_never_initialized(self):
        wrong = bytearray(bs.raw_encode(9, 0, 0))
        wrong[8] = 2
        struct.pack_into('<I', wrong, 508, zlib.crc32(wrong[:508]))
        crc = bytes(wrong[:8]) + b'\x01' + bytes(wrong[9:])
        for a, b in [(bytes(512), bytes(512)), (wrong, crc),
                     (bs.raw_encode(1, 0, 1), bs.raw_encode(1, 0, 0))]:
            self.put(A, a)
            self.put(B, b)
            self.assertTrue(self.raw.read_state()['fail_closed'])
            for fn in (self.raw.arm, self.raw.clear):
                with self.assertRaises(bs.RawFormatError):
                    fn()
            self.assertEqual(self.pair(), (a, b))

    def test_one_bad_copy_readable_not_writable(self):
        self.put(A, bytes(512))
        self.assertEqual(self.raw.read_state()['selected'], 1)
        for fn in (self.raw.arm, self.raw.clear):
            with self.assertRaises(bs.RawFormatError):
                fn()

    def test_signed_delta_and_ambiguous_span(self):
        self.put(A, bs.raw_encode(0xfffffffe, 0, 0))
        self.assertEqual(self.raw.read_state()['selected'], 1)
        with self.assertRaisesRegex(bs.RawFormatError, 'span'):
            self.raw.arm()

    def test_exhaustion_and_no_wrap(self):
        for seq in [0xffffffff, 0xfffffffe]:
            self.put(A, bs.raw_encode(seq, 0, 1))
            self.put(B, bs.raw_encode(seq - 1, 0, 0))
            before = self.pair()
            with self.assertRaisesRegex(bs.RawFormatError, 'exhausted'):
                self.raw.clear()
            self.assertEqual(before, self.pair())
            if seq == 0xffffffff:
                step = bs.raw_simulate_boot(self.raw.read_state(), 1)
                self.assertEqual(step['route'], 'bootcmd(stable)')
                self.assertEqual(step['env']['bootcount_stored'], 0)

    def test_no_room_for_full_trial(self):
        self.put(A, bs.raw_encode(0xfffffffb, 0, 0))
        self.put(B, bs.raw_encode(0xfffffffa, 0, 0))
        with self.assertRaisesRegex(bs.RawFormatError, 'budget'):
            self.raw.arm()

    def test_stale_armed_before_and_after_clear(self):
        for count, route in [(0, 'bootcmd(candidate)'), (1, 'altbootcmd(stable)')]:
            self.put(A, bs.raw_encode(77, 0, 0))
            self.put(B, bs.raw_encode(76, count, 1))
            self.put(A, b'X')
            self.assertEqual(bs.raw_simulate_boot(self.raw.read_state(), 1)['route'], route)
            self.put(A, bs.raw_encode(77, 0, 0))
            self.raw.clear()
            self.put(B, b'X')
            self.assertEqual(bs.raw_simulate_boot(self.raw.read_state(), 1)['route'], 'bootcmd(stable)')

    def test_interrupted_second_clear(self):
        self.raw.arm()
        write = os.pwrite
        def interrupt(fd, buf, pos):
            if pos == B:
                raise OSError('power loss')
            return write(fd, buf, pos)
        with patch.object(os, 'pwrite', interrupt), self.assertRaises(OSError):
            self.raw.clear()
        self.assertEqual(self.raw.read_state()['upgrade_available'], 0)
        self.assertEqual(self.pair()[1][10], 1)
        self.raw.clear()
        self.assertEqual([r[10] for r in self.pair()], [0, 0])

    def test_first_clear_failure_is_not_success(self):
        self.raw.arm()
        before = self.pair()
        with patch.object(os, 'pwrite', side_effect=OSError), self.assertRaises(OSError):
            self.raw.clear()
        self.assertEqual(before, self.pair())

    def test_partial_sector_power_loss(self):
        write = os.pwrite
        with patch.object(os, 'pwrite', lambda fd, buf, pos: write(fd, buf[:256], pos)):
            with self.assertRaisesRegex(bs.RawFormatError, 'short sector write'):
                self.raw.arm()
        state = self.raw.read_state()
        self.assertEqual(state['sequence'], 10)
        self.assertFalse(state['records'][1]['usable'])

    def test_readback_and_sync_errors(self):
        with patch.object(os, 'pwrite', return_value=512), self.assertRaisesRegex(bs.RawFormatError, 'readback'):
            self.raw.arm()
        with patch.object(os, 'fsync', side_effect=OSError), self.assertRaises(OSError):
            self.raw.arm()

    def test_read_failure_or_short_read(self):
        before = self.pair()
        for result in [OSError('read'), b'']:
            with patch.object(os, 'pread', side_effect=[result]), self.assertRaises((bs.RawFormatError, OSError)):
                self.raw.arm()
        self.assertEqual(before, self.pair())

    def test_identity_and_capacity(self):
        dev = Path('/dev/mmcblk2')
        size = 0x1d2000000
        from types import SimpleNamespace
        info = SimpleNamespace(st_rdev=os.makedev(179, 0))
        attrs = {'dev':'179:0', 'type':'MMC', 'manfid':'0xd6', 'name':'HBD08G',
                 'logical_block_size':'512', 'size':str(size // 512)}
        with patch.object(Path, 'read_text', lambda p, **kw: attrs[p.name]):
            bs.check_emmc(dev, info, size)
            for key in attrs:
                with patch.dict(attrs, {key:'0'}), self.assertRaises(bs.RawFormatError):
                    bs.check_emmc(dev, info, size)
            with self.assertRaises(bs.RawFormatError):
                bs.check_emmc(dev, info, size - 512)

    def test_reject_symlink_and_non_file_fixture(self):
        link = self.path.with_suffix('.link')
        link.symlink_to(self.path)
        with self.assertRaises(OSError):
            bs.RawBootState(link, True)
        with self.assertRaises(bs.RawFormatError):
            bs.RawBootState(Path('/dev/null'))

    def test_exclusive_lock_across_aliases(self):
        alias = self.path.with_suffix('.alias')
        os.link(self.path, alias)
        with alias.open('rb') as other, self.assertRaises(BlockingIOError):
            bs.fcntl.flock(other, bs.fcntl.LOCK_EX | bs.fcntl.LOCK_NB)

    def test_retired_and_implicit_options_rejected(self):
        before = self.pair()
        for opts in [['--backend', 'ext4'], ['--backend', 'bootcount-fs'], [],
                     ['--backend', 'raw', 'legacy.bin'], ['--backend','raw','--raw-lba-a','0']]:
            r = subprocess.run([sys.executable, str(TOOL), 'arm', '--raw-image', str(self.path), *opts],
                               capture_output=True, timeout=5)
            self.assertEqual(r.returncode, 2, r.stderr)
        self.assertEqual(before, self.pair())

    def test_rescue_only_dispatches_strict_inspect(self):
        # Oracle relocated under tests/reference/legacy-ota in P16.4.
        rescue = TOOL.parents[3] / 'rescue' / 'eaidk-rescue'
        for name, response in [('findmnt', 'echo /dev/mmcblk0p2'),
                               ('eaidk-bootstate', 'echo "$@"')]:
            stub = self.path.parent / name
            stub.write_text('#!/bin/sh\n' + response + '\n')
            stub.chmod(0o700)
        def run(*opts):
            return subprocess.run(['/bin/bash', str(rescue), 'bootstate', *opts],
                                  env={'PATH': str(self.path.parent)}, capture_output=True, text=True)
        result = run()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), 'inspect --backend raw --raw-device /dev/mmcblk2 --strict --json')
        for action in ('arm', 'clear'):
            result = run(action, '--allow-block-write')
            self.assertEqual(result.returncode, 1)
            self.assertEqual(result.stdout, '')
