"""Exercise the real OTA CLI and RAW operator on isolated Linux/WSL images."""
import json
import os
import pathlib
import shlex
import zlib
import subprocess
import unittest
from datetime import datetime, timedelta, timezone

HERE = pathlib.Path(__file__).resolve().parent
TOOL = HERE.parent / "eaidk-ota"

MARKER = "RawBootstateBackend 1"
RELEASE = "6.18.54-eaidk310-zramfix1"
BUNDLE = "989093725bdec974ebda8a031dcb083bcc7802ba51ae7c24a143557834505f06"
A, B = 0x6400, 0x7800


class RawBackendFixtureTests(unittest.TestCase):
    @classmethod
    def wsl(cls, command: str, timeout: int = 120) -> subprocess.CompletedProcess:
        prefix = ["wsl", "-d", "Ubuntu-24.04", "-u", "Fog", "--exec"] if os.name == "nt" else []
        return subprocess.run(prefix + ["bash", "-c", command],
                              text=True, capture_output=True, timeout=timeout)

    @classmethod
    def setUpClass(cls):
        location = cls.wsl("mktemp -d /tmp/eaidk-backend.XXXXXXXXXX")
        if location.returncode:
            raise RuntimeError(location.stderr)
        cls.root = location.stdout.strip()
        cls.addClassCleanup(cls.wsl, f"rm -rf -- {shlex.quote(cls.root)}")
        cls.wsl_tool = f"{cls.root}/eaidk-bootstate"
        # Run both programs from Linux storage without changing repository modes.
        src = shlex.quote(TOOL.parent.as_posix().replace('D:/', '/mnt/d/'))
        prep = cls.wsl(f"cp {src}/eaidk-bootstate {src}/eaidk-ota {cls.root}/ && "
                       f"chmod +x {cls.wsl_tool} && {cls.wsl_tool} --help >/dev/null")
        if prep.returncode:
            raise RuntimeError(prep.stderr)

    def setUp(self):
        self.work = f"{self.root}/{self._testMethodName}"
        r = self.wsl(
            f"mkdir -p {self.work}/boot/eaidk-ota "
            f"{self.work}/state {self.work}/config {self.work}/run "
            f"{self.work}/feeder-bin {self.work}/wd")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.boot = f"{self.work}/boot"
        # P8.2 watchdog-handoff gates: provide the feeder infrastructure the
        # pre-arm contract demands (stub binary + conditioned unit + device).
        feeder = f"{self.work}/feeder-bin/eaidk-trial-feed"
        unit = f"{self.work}/feeder-bin/eaidk-trial-feed.service"
        self.wsl(f"printf '#!/bin/sh\\necho stub\\n' > {feeder} && "
                 f"chmod +x {feeder} && "
                 f"printf '[Unit]\\nConditionKernelCommandLine="
                 f"eaidk_ota_trial\\n\\n[Service]\\n"
                 f"ExecStart=/usr/local/sbin/eaidk-trial-feed\\n' "
                 f"> {unit} && touch {self.work}/wd/watchdog0")
        self.tool_args = (f"--state-dir {self.work}/state --boot-dir {self.boot} "
                          f"--config-dir {self.work}/config --run-dir {self.work}/run "
                          f"--modules-dir {self.work}/modules "
                          f"--trial-feed-bin {feeder} "
                          f"--trial-feed-unit {unit} "
                          f"--watchdog-dev {self.work}/wd/watchdog0 "
                          f"--bootstate-tool {self.wsl_tool}")
        self.raw_dev = f"{self.work}/mmcblk2.fixture"
        r = self.wsl(f"truncate -s 16777216 {self.raw_dev}")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.tool_args += f" --raw-device {self.raw_dev}"

    def run_tool(self, args: str, backend: str = "raw", json_mode: bool = True):
        flag = "--json " if json_mode else ""
        return self.wsl(f"python3 {self.root}/eaidk-ota {flag}"
                        f"--backend {backend} {self.tool_args} {args}")

    def add_marker(self):
        r = self.wsl(f"printf '%s\\n' '{MARKER}' > {self.boot}/eaidk-ota/BACKEND")
        self.assertEqual(r.returncode, 0, r.stderr)

    def seed(self, lba, seq, armed=0, count=0):
        # Independent wire-format fixture: provisioning is not a CLI operation.
        body = b'EA310BS1' + bytes([1, count, armed, 0]) + seq.to_bytes(4, 'little') + bytes(492)
        record = body + zlib.crc32(body).to_bytes(4, 'little')
        r = self.wsl(f"python3 -c \"with open('{self.raw_dev}', 'r+b') as f: "
                     f"f.seek({lba} * 512); f.write(bytes.fromhex('{record.hex()}'))\"")
        self.assertEqual(r.returncode, 0, r.stderr)

    def craft_state(self, state: str, *, blank=False):
        if not blank and not getattr(self, 'initialized', False):
            self.seed(A, 1)
            self.seed(B, 2)
            self.initialized = True
        # P8.1: the pre-arm contract requires a complete, consistent candidate
        # deployment (conf + versioned assets + modules + identity), so the
        # fixture builds that world for every crafted state.
        script = (
            "import hashlib, json, pathlib, shutil\n"
            f"work = pathlib.Path({self.work!r})\n"
            "release = '6.18.54-eaidk310-zramfix1'\n"
            "bundle = '989093725bdec974ebda8a031dcb083bcc7802ba"
            "51ae7c24a143557834505f06'\n"
            "boot = work / 'boot'\n"
            "staging = work / 'state' / 'staging' / release\n"
            "mods = work / 'modules' / release\n"
            "for d in (boot / 'extlinux', boot / 'dtb/rockchip',\n"
            "          staging / 'boot' / 'dtb/rockchip',\n"
            "          staging / 'root/lib/modules' / release,\n"
            "          mods / 'kernel', boot / 'eaidk-ota'):\n"
            "    d.mkdir(parents=True, exist_ok=True)\n"
            "def blob(p):\n"
            "    p.write_bytes(release.encode() + bytes(4096))\n"
            "img = boot / ('Image-' + release)\n"
            "uin = boot / ('uInitrd-' + release)\n"
            "dtb = boot / 'dtb/rockchip' / ('rk3328-eaidk-310-' + release + '.dtb')\n"
            "for f in (img, uin, dtb):\n"
            "    blob(f)\n"
            "shutil.copy(img, staging / 'boot' / img.name)\n"
            "shutil.copy(uin, staging / 'boot' / uin.name)\n"
            "shutil.copy(dtb, staging / 'boot/dtb/rockchip' / dtb.name)\n"
            "(mods / 'modules.dep').write_text('kernel/board_test.ko: \\n')\n"
            "(mods / '.eaidk-ota-installed').write_text("
            "'release=' + release + '\\nbundle=' + bundle + '\\n')\n"
            "(mods / 'kernel' / 'board_test.ko').write_bytes(b'fake')\n"
            "shutil.copy(mods / 'modules.dep', "
            "staging / 'root/lib/modules' / release / 'modules.dep')\n"
            "marker = 'eaidk_ota_trial=' + release + '@' + bundle[:12]\n"
            "append = 'root=UUID=781e1dc3-166b-46e9-8578-4b9c003d7305 ' + marker\n"
            "label = 'rockchip-kernel-' + release + '-test'\n"
            "(boot / 'extlinux' / 'extlinux.conf').write_text("
            "'default rockchip-kernel-' + release + '\\n' + "
            "'label rockchip-kernel-' + release + '\\n' + "
            "'    APPEND root=UUID=781e1dc3-166b-46e9-8578-4b9c003d7305\\n')\n"
            "(boot / 'extlinux' / 'extlinux-candidate.conf').write_text("
            "'default ' + label + '\\n' + 'label ' + label + '\\n' + "
            "'    LINUX  /Image-' + release + '\\n' + "
            "'    FDT    /dtb/rockchip/rk3328-eaidk-310-' + release + '.dtb\\n' + "
            "'    INITRD /uInitrd-' + release + '\\n' + "
            "'    APPEND ' + append + '\\n')\n"
            "identity = {'release': release, 'bundle_sha256': bundle,\n"
            "            'backend': 'RAW_REDUNDANT', 'marker': marker,\n"
            "            'conf': str(boot / 'extlinux/extlinux-candidate.conf'),\n"
            "            'conf_sha256': hashlib.sha256((boot / "
            "'extlinux/extlinux-candidate.conf').read_bytes()).hexdigest(),\n"
            "            'stable_default': 'rockchip-kernel-' + release,\n"
            "            'parsed': {'label': label, 'linux': '/Image-' + release,\n"
            "                       'fdt': '/dtb/rockchip/rk3328-eaidk-310-' + release"
            " + '.dtb',\n"
            "                       'initrd': '/uInitrd-' + release,\n"
            "                       'append': append, 'marker': marker}}\n"
            "payload = {'state': " + json.dumps(state) + ",\n"
            "           'updated': '2026-10-01T00:00:00+00:00',\n"
            "           'release': release, 'bundle_sha256': bundle,\n"
            "           'candidate_identity': identity}\n"
            "(work / 'state' / 'state.json').write_text("
            "json.dumps(payload, indent=2) + '\\n')\n"
            "print('CRAFT_OK')\n")
        r = self.wsl(f"python3 - <<'PYEOF'\n{script}\nPYEOF")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def grant_authorization(self, *, expired=False, unbound=False, **binding):
        expiry = datetime.now(timezone.utc) + timedelta(minutes=-1 if expired else 15)
        token = dict(expires=expiry.isoformat(), tty='fixture', ttl_seconds=900)
        if not unbound:
            token['binding'] = dict(candidate=RELEASE, bundle_sha256=BUNDLE,
                                    backend='RAW_REDUNDANT', stable='rockchip-kernel-' + RELEASE)
            token['binding'].update(binding)
        token = json.dumps(token)
        r = self.wsl(
            f"printf '%s\\n' '{token}' > {self.work}/run/local-authorization && "
            f"touch {self.work}/config/allow-boot-mutation")
        self.assertEqual(r.returncode, 0, r.stderr)

    def state_of(self) -> str:
        r = self.wsl(f"cat {self.work}/state/state.json")
        return json.loads(r.stdout)["state"]

    # ---------------------------------------------------------------- tests --

    def test_forced_backend_without_marker_refuses_with_marker_reason(self):
        r = self.run_tool("try")
        self.assertEqual(r.returncode, 4, r.stdout)
        self.assertIn("not installed", r.stdout + r.stderr)
        self.assertIn("BACKEND", r.stdout + r.stderr)

    def test_status_without_marker_degrades_to_nobackend(self):
        r = self.run_tool("status", backend="auto", json_mode=True)
        data = json.loads(r.stdout)
        self.assertEqual(data["active_backend"], "NoBackend")
        self.assertFalse(data["backend_available"])

    def test_arm_refuses_without_authorization_even_with_backend(self):
        self.add_marker()
        self.craft_state("STAGED")
        r = self.run_tool("try")
        self.assertEqual(r.returncode, 3, r.stdout)

        self.assert_record(A, 1, 0)
        self.assert_record(B, 2, 0)

    def test_arm_is_idempotent_when_already_armed(self):
        self.test_arm_full_flow_writes_armed_bootstate()
        r = self.run_tool("try")
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("already armed", r.stdout)
        self.assertEqual(self.state_of(), "ARMED")
        self.assert_record(A, 3, 1)
        self.assert_record(B, 2, 0)

    def test_arm_requires_staged_candidate(self):
        self.add_marker()
        self.craft_state("IDLE")
        self.grant_authorization()
        r = self.run_tool("try")
        self.assertEqual(r.returncode, 5, r.stdout)
        self.assertIn("staged candidate", r.stdout + r.stderr)

    def test_commit_still_refused_without_backend(self):
        self.craft_state("HEALTHY")
        self.grant_authorization()
        r = self.run_tool("commit", backend="none")
        self.assertEqual(r.returncode, 4, r.stdout)
        self.assertIn("RawBootstateBackend", r.stdout + r.stderr)
        self.assertIn("flashed and validated", r.stdout + r.stderr)

    def test_blank_raw_refuses_arm_without_writes(self):
        self.add_marker()
        self.craft_state('STAGED', blank=True)
        self.grant_authorization()
        r = self.run_tool('try')
        self.assertEqual(r.returncode, 3, r.stdout + r.stderr)
        self.assertIn('raw_state_currently_safe', r.stdout)
        self.assertEqual(self.state_of(), 'STAGED')
        for lba in (0x6400, 0x7800):
            self.assertEqual(self.record_hex(lba), '00' * 512)

    def record_hex(self, lba: int) -> str:
        cmd = ("dd if=" + self.raw_dev + " bs=512 skip=" + str(lba) +
               " count=1 status=none | od -An -tx1 -v | tr -d ' \\n'")
        r = self.wsl(cmd)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.strip()

    def assert_record(self, lba, sequence, armed):
        raw = bytes.fromhex(self.record_hex(lba))
        self.assertEqual(len(raw), 512)
        self.assertEqual(raw[:12], b'EA310BS1' + bytes([1, 0, armed, 0]))
        self.assertEqual(int.from_bytes(raw[12:16], 'little'), sequence)
        self.assertEqual(int.from_bytes(raw[508:], 'little'), zlib.crc32(raw[:508]))

    def test_status_reports_backend_and_bootstate(self):
        self.add_marker()
        r = self.run_tool('status')
        self.assertEqual(r.returncode, 0, r.stderr)
        data = json.loads(r.stdout)
        self.assertEqual(data['active_backend'], 'RawBootstateBackend')
        self.assertTrue(data['backend_available'])
        self.assertTrue(data['bootstate']['fail_closed'])

    def test_arm_full_flow_writes_armed_bootstate(self):
        self.add_marker()
        self.craft_state('STAGED')
        self.grant_authorization()
        r = self.run_tool('try')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.state_of(), 'ARMED')
        self.assert_record(0x6400, 3, 1)
        self.assert_record(B, 2, 0)

    def assert_clear(self, state, command, expected):
        self.test_arm_full_flow_writes_armed_bootstate()
        # Successful U-Boot trial store; watchdog rollback stores again.
        self.seed(B, 4, armed=1, count=1)
        if command == 'rollback':
            self.seed(A, 5, armed=1, count=2)
        self.craft_state(state)
        self.grant_authorization()
        r = self.run_tool(command)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.state_of(), expected)
        self.assert_record(A, 7 if command == 'rollback' else 5, 0)
        self.assert_record(B, 6, 0)

    def test_commit_clears_bootstate_and_commits(self):
        self.assert_clear('HEALTHY', 'commit', 'COMMITTED')

    def test_rollback_clears_bootstate(self):
        self.assert_clear('ROLLBACK_PENDING', 'rollback', 'ROLLED_BACK')

    def test_auto_routes_raw_marker(self):
        self.add_marker()
        r = self.run_tool("status", backend="auto")
        data = json.loads(r.stdout)
        self.assertEqual(data["active_backend"], "RawBootstateBackend")
        self.assertTrue(data["backend_available"])

    def test_retired_cli_and_marker_do_not_select_raw(self):
        self.craft_state('STAGED')
        self.grant_authorization()
        self.add_marker()
        for name in ('bootcount-fs', 'ext4'):
            self.assertEqual(self.run_tool('arm', backend=name).returncode, 2)
        for marker in ('BootcountFsBackend 1', 'RawBootstateBackend 2', MARKER + ' extra'):
            self.wsl(f"printf '%s\\n' '{marker}' > {self.boot}/eaidk-ota/BACKEND")
            self.assertEqual(self.run_tool('arm', 'auto').returncode, 4)
            self.assertEqual(self.run_tool('arm', 'raw').returncode, 4)
        self.assert_record(A, 1, 0)
        self.assert_record(B, 2, 0)

    def test_symlink_marker_fails_closed(self):
        self.add_marker()
        marker = f'{self.boot}/eaidk-ota/BACKEND'
        self.assertEqual(self.wsl(f'mv {marker} {marker}.old && ln -s {marker}.old {marker}').returncode, 0)
        self.assertEqual(self.run_tool('arm').returncode, 4)

    def test_expired_unbound_or_different_candidate_refused(self):
        self.add_marker()
        self.craft_state('STAGED')
        for mismatch in (dict(expired=True), dict(unbound=True), dict(candidate='stale'),
                         dict(bundle_sha256='0' * 64), dict(backend='ext4'), dict(stable='old')):
            with self.subTest(mismatch=mismatch):
                self.grant_authorization(**mismatch)
                self.assertEqual(self.run_tool('arm').returncode, 3)
        self.assertEqual(self.state_of(), 'STAGED')
        self.assert_record(A, 1, 0)
        self.assert_record(B, 2, 0)

    def test_stale_candidate_conf_refused(self):
        self.add_marker()
        self.craft_state('STAGED')
        self.grant_authorization()
        self.wsl(f'echo "# drift" >> {self.boot}/extlinux/extlinux-candidate.conf')
        r = self.run_tool('arm')
        self.assertEqual(r.returncode, 3)
        self.assertIn('candidate_conf_identity_matches_plan', r.stdout)
        self.assert_record(A, 1, 0)
        self.assert_record(B, 2, 0)

    def test_degraded_pair_blocks_arm(self):
        self.add_marker()
        self.craft_state('STAGED', blank=True)
        self.grant_authorization()
        self.seed(B, 2)
        r = self.run_tool('arm')
        self.assertEqual(r.returncode, 3)
        self.assertIn('raw_redundant_pair_valid', r.stdout)
        self.assertEqual(self.record_hex(A), '00' * 512)
        self.assert_record(B, 2, 0)

    def test_armed_state_does_not_mask_different_sequence(self):
        self.test_arm_full_flow_writes_armed_bootstate()
        self.seed(B, 4, armed=1)
        self.assertEqual(self.run_tool('arm').returncode, 3)
        self.assert_record(A, 3, 1)
        self.assert_record(B, 4, 1)

    def test_armed_record_blocks_fresh_staged_candidate(self):
        self.test_arm_full_flow_writes_armed_bootstate()
        self.craft_state('STAGED')
        self.assertEqual(self.run_tool('arm').returncode, 3)
        self.assert_record(A, 3, 1)
        self.assert_record(B, 2, 0)

    def test_latest_a_arms_b(self):
        self.add_marker()
        self.craft_state('STAGED')
        self.seed(A, 3)
        self.grant_authorization()
        self.assertEqual(self.run_tool('arm', 'auto').returncode, 0)
        self.assert_record(A, 3, 0)
        self.assert_record(B, 4, 1)

    def test_wrong_authorization_blocks_commit_and_rollback(self):
        self.test_arm_full_flow_writes_armed_bootstate()
        self.craft_state('HEALTHY')
        self.grant_authorization(bundle_sha256='0' * 64)
        for command in ('commit', 'rollback'):
            self.assertEqual(self.run_tool(command).returncode, 3)
        self.assertEqual(self.state_of(), 'HEALTHY')
        self.assert_record(A, 3, 1)
        self.assert_record(B, 2, 0)

    def test_exhausted_clear_budget_never_claims_commit(self):
        self.test_arm_full_flow_writes_armed_bootstate()
        self.craft_state('HEALTHY')
        # Refuse before promoting when clear cannot finish both stores.
        self.seed(A, 0xfffffffd, armed=1)
        self.seed(B, 0xfffffffe, armed=1, count=1)
        result = self.run_tool('commit')
        self.assertEqual(result.returncode, 4)
        self.assertIn('sequence budget', result.stdout + result.stderr)
        self.assertEqual(self.state_of(), 'HEALTHY')
        self.assert_record(A, 0xfffffffd, 1)

    def test_watchdog_rollback_cannot_be_committed(self):
        self.test_arm_full_flow_writes_armed_bootstate()
        self.craft_state('HEALTHY')
        self.seed(B, 4, armed=1, count=1)
        self.seed(A, 5, armed=1, count=2)
        self.assertEqual(self.run_tool('commit').returncode, 5)
        self.assertEqual(self.state_of(), 'HEALTHY')
        self.assertEqual(self.run_tool('rollback').returncode, 0)
        self.assert_record(A, 7, 0)
        self.assert_record(B, 6, 0)

    def test_failed_clear_preserves_state_and_retry(self):
        self.test_arm_full_flow_writes_armed_bootstate()
        self.craft_state('HEALTHY')
        wrapper = f'{self.work}/helper'
        script = ('#!/bin/sh\ncase "$1" in\n'
                  '  inspect) for arg do [ "$arg" != --allow-block-write ] || exit 8; done ;;\n'
                  '  clear) echo "simulated EIO" >&2; exit 9 ;;\nesac\n'
                  f'exec {self.wsl_tool} "$@"\n')
        self.assertEqual(self.wsl(f'printf %s {shlex.quote(script)} > {wrapper} && '
                                  f'chmod +x {wrapper}').returncode, 0)
        original = self.tool_args
        self.tool_args = original.replace(self.wsl_tool, wrapper)
        result = self.run_tool('commit')
        self.assertEqual(result.returncode, 1)
        self.assertIn('simulated EIO', result.stdout + result.stderr)
        self.assertEqual(self.state_of(), 'HEALTHY')
        self.assert_record(A, 3, 1)
        self.assert_record(B, 2, 0)
        self.tool_args = original
        self.assertEqual(self.run_tool('commit').returncode, 0)
        self.assert_record(A, 5, 0)
        self.assert_record(B, 4, 0)

    def test_raw_commit_clears_state(self):
        self.add_marker()
        self.craft_state("HEALTHY")
        self.grant_authorization()
        self.assertEqual(self.run_tool("try").returncode, 5)
        self.craft_state("STAGED")
        self.assertEqual(self.run_tool("try").returncode, 0)
        self.craft_state("HEALTHY")
        r = self.run_tool("commit")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.state_of(), "COMMITTED")
        # clear wrote the committed record into the OTHER copy (B)
        self.assert_record(0x7800, 4, 0)
        self.assert_record(A, 5, 0)

if __name__ == "__main__":
    unittest.main()
