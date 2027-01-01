#!/usr/bin/env python3
"""Credential-free policy checks for the P11 WireGuard deployment assets."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parent / "wireguard"


class TestWireGuardAssets(unittest.TestCase):
    def test_board_preserves_native_manager(self):
        board = (ROOT / 'install-board.sh').read_text(encoding='utf-8')
        self.assertFalse(any('install ' in line and '/usr/local/sbin/eaidk-wg' in line
                             for line in board.splitlines()))
        preflight = board.split('if [[ ! -f "$ENV_FILE" ]]', 1)[0]
        self.assertIn('/usr/local/sbin/eaidk-wg -ef /usr/local/bin/eaidk', preflight)
        self.assertIn('/usr/local/bin/eaidk --version', preflight)
        self.assertIn('ExecStart=/usr/local/sbin/eaidk-wg policy guard', board)
        self.assertNotIn('ExecStart=/usr/local/sbin/wg-eaidk-policy.sh guard', board)

    def test_strict_wss_is_mandatory_and_service_scoped(self):
        board = (ROOT / 'install-board.sh').read_text(encoding='utf-8')
        server = (ROOT / 'install-server.sh').read_text(encoding='utf-8')
        starts = [s for s in board.splitlines() if 'ExecStart=/usr/local/bin/wstunnel client' in s]
        self.assertEqual(len(starts), 1)
        self.assertIn('--tls-verify-certificate', starts[0])
        self.assertIn('--tls-sni-override $WG_TLS_SERVER_NAME', starts[0])
        self.assertIn('wss://$WG_PUBLIC_ENDPOINT', starts[0])
        self.assertIn('SSL_CERT_FILE=/etc/eaidk-wg/wss-ca.pem SSL_CERT_DIR=/etc/eaidk-wg/empty-trust', board)
        self.assertNotIn('update-ca-certificates', board)
        self.assertNotIn('issuer/ca.key', board)
        self.assertIn('issue-wss.sh" init', server)
        self.assertNotIn('openssl req -x509', server)

    def test_wireguard_tools_does_not_recommend_a_second_kernel(self):
        for path in ROOT.glob('install-*.sh'):
            text = path.read_text(encoding='utf-8')
            self.assertIn('need_pkgs+=(wireguard-tools)', text, path.name)
            installs = re.findall(r'(?m)^[^#\n]*\bapt-get\s+install\b[^\n]*', text)
            self.assertTrue(installs, path.name)
            for line in installs:
                self.assertIn('--no-install-recommends', line.split(), path.name)
            self.assertNotIn('/etc/apt/apt.conf', text, path.name)

    def test_examples_have_only_placeholders(self):
        for path in (ROOT / "examples").iterdir():
            text = path.read_text(encoding="utf-8")
            # A WireGuard key is 43 base64 characters followed by '='.
            self.assertIsNone(re.search(r"[A-Za-z0-9+/]{43}=", text), path.name)
            self.assertIn("REPLACE", text.upper(), path.name)
            self.assertNotIn("BEGIN PRIVATE KEY", text)

    def test_mtu_consistent_across_roles(self):
        for relative in ("install-server.sh", "install-board.sh", "examples/server.env.example", "examples/board.env.example"):
            text = (ROOT / relative).read_text(encoding="utf-8")
            self.assertRegex(text, r"1280", relative)
        self.assertIn("MTU = 1280", (ROOT / "examples/wg-eaidk.server.conf.example").read_text(encoding="utf-8"))
        self.assertIn("MTU = 1280", (ROOT / "examples/wg-eaidk.board.conf.example").read_text(encoding="utf-8"))

    def test_transport_binary_is_pinned_per_architecture(self):
        for name in ("install-server.sh", "install-board.sh"):
            text = (ROOT / name).read_text(encoding="utf-8")
            self.assertIn("v10.5.2", text)
            self.assertIn("6f319279a5da12cf3158872e5ef408d1bfe3236e3a3cb3cd8467c95fbd8179d0", text)
            self.assertIn("c2f6198fde46a064e7b1a703fbe4be3cc774bd29bbc738782eb5855492d18717", text)
            self.assertIn("checksum mismatch", text)

    def test_no_global_firewall_flush_or_route_reset(self):
        for path in ROOT.rglob("*.sh"):
            text = path.read_text(encoding="utf-8")
            self.assertNotRegex(text, r"\bnft\s+flush\s+ruleset\b", path.name)
            self.assertNotRegex(text, r"\bip\s+route\s+flush\s+cache\b", path.name)
            self.assertNotRegex(text, r"\biptables\s+-F\b", path.name)

    def test_installers_are_paced_and_do_not_echo_private_keys(self):
        for name in ("install-server.sh", "install-board.sh"):
            text = (ROOT / name).read_text(encoding="utf-8")
            self.assertIn("StartLimitIntervalSec=0", text)
            self.assertIn("RestartSteps=5", text)
            self.assertIn("RestartMaxDelaySec=60s", text)
            self.assertNotIn("cat /etc/wireguard/wg-eaidk.key)", text.split("wg pubkey", 1)[0])

    def test_guard_only_manages_its_own_policy(self):
        text = (ROOT / "board/wg-eaidk-policy.sh").read_text(encoding="utf-8")
        self.assertIn('recover_unit "$WG_UNIT"', text)
        self.assertIn('recover_unit "$WSTUNNEL_UNIT"', text)
        self.assertIn("if healthy; then", text)
        self.assertIn("remove_policy", text)
        self.assertIn("policy removed, original IPv4 routing restored", text)
        self.assertIn("maybe_restart_stale_transport", text)
        self.assertIn("COOLDOWN", text)
        self.assertIn("wg_eaidk_policy", ROOT.joinpath("board/nft-wg-policy.nft").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
