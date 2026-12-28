"""Unit tests for tools/eaidk-health (offline: fixture roots, no board)."""

import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest import mock

_TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_loader(
    "eaidk_health",
    importlib.machinery.SourceFileLoader(
        "eaidk_health", os.path.join(_TOOLS_DIR, "eaidk-health")))
h = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(h)


def _touch(path, content):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as fh:
        fh.write(content)


class TestParseMmStat(unittest.TestCase):
    def test_normal(self):
        stats = h.parse_mm_stat("4194304 65 20480 384 0 0\n")
        self.assertEqual(stats["data_bytes"], 4194304)
        self.assertEqual(stats["compr_bytes"], 65)
        self.assertEqual(stats["mem_used_bytes"], 20480)
        self.assertEqual(stats["disksize_used_bytes"], 384)
        self.assertAlmostEqual(stats["compression_ratio"], 64527.75, places=1)

    def test_zero_compressed(self):
        stats = h.parse_mm_stat("4096 0 0 0 0 0")
        self.assertIsNone(stats["compression_ratio"])

    def test_garbage(self):
        self.assertIsNone(h.parse_mm_stat(""))
        self.assertIsNone(h.parse_mm_stat("1 2"))
        self.assertIsNone(h.parse_mm_stat("a b c d"))


class TestParseAnalyze(unittest.TestCase):
    def test_kernel_userspace_total(self):
        line = ("Startup finished in 5.163s (kernel) + 26.381s (userspace) "
                "= 31.544s")
        res = h.parse_systemd_analyze(line)
        self.assertEqual(res["kernel_s"], 5.163)
        self.assertEqual(res["userspace_s"], 26.381)
        self.assertEqual(res["total_s"], 31.544)
        self.assertIsNone(res["initrd_s"])

    def test_with_initrd_no_total(self):
        line = ("Startup finished in 2.0s (kernel) + 1.5s (initrd) "
                "+ 8.25s (userspace)")
        res = h.parse_systemd_analyze(line)
        self.assertEqual(res["initrd_s"], 1.5)
        self.assertAlmostEqual(res["total_s"], 11.75, places=2)


class TestCollectZram(unittest.TestCase):
    def test_fixture(self):
        with tempfile.TemporaryDirectory() as root:
            zram = os.path.join(root, "block", "zram0")
            _touch(os.path.join(zram, "queue", "disksize"), "402653184\n")
            _touch(os.path.join(zram, "comp_algorithm"),
                   "lzo lzo-rle [lz4] zstd\n")
            _touch(os.path.join(zram, "max_comp_streams"), "4\n")
            _touch(os.path.join(zram, "mm_stat"), "20480 512 1024 4 0 0\n")
            with mock.patch.object(h, "SYS", root):
                data = h.collect_zram()
        self.assertEqual(data["device"], "zram0")
        self.assertEqual(data["disksize_bytes"], 402653184)
        self.assertEqual(data["algorithm"], "lz4")
        self.assertEqual(data["streams"], 4)
        self.assertEqual(data["usage"]["data_bytes"], 20480)
        self.assertEqual(data["usage"]["compr_bytes"], 512)
        self.assertEqual(data["usage"]["compression_ratio"], 40.0)

    def test_absent(self):
        with tempfile.TemporaryDirectory() as root:
            with mock.patch.object(h, "SYS", root):
                data = h.collect_zram()
        self.assertIsNone(data["device"])


class TestCollectEmmcSysfs(unittest.TestCase):
    def test_fixture(self):
        with tempfile.TemporaryDirectory() as root:
            # Windows forbids ':' in directory names, so the fixture device
            # uses a colon-free alias; the collector globs mmc* anyway.
            dev = os.path.join(root, "class", "mmc_host", "mmc2", "mmc2a0001")
            _touch(os.path.join(dev, "pre_eol_info"), "0x01\n")
            _touch(os.path.join(dev, "device_life_time_est_typ_a"), "0x01\n")
            _touch(os.path.join(dev, "device_life_time_est_typ_b"), "0x02\n")
            _touch(os.path.join(dev, "cid"), "13014b4a\n")
            _touch(os.path.join(dev, "name"), "HBD08G\n")
            blk = os.path.join(root, "block", "mmcblk2")
            _touch(os.path.join(blk, "size"), "15269888\n")
            # fake the device backlink with a plain file + mocked readlink
            _touch(os.path.join(blk, "device"), "")
            with mock.patch.object(h, "SYS", root), \
                 mock.patch.object(os.path, "islink", return_value=True), \
                 mock.patch.object(os, "readlink",
                                   return_value="mmc2a0001"):
                data = h.collect_emmc_sysfs()
        self.assertEqual(data["device"], "mmc2a0001")
        self.assertEqual(data["health"]["pre_eol_info"], "0x01")
        self.assertEqual(data["health"]["device_life_time_est_typ_a"], "0x01")
        self.assertEqual(data["health"]["device_life_time_est_typ_b"], "0x02")
        self.assertEqual(data["name"], "HBD08G")
        self.assertEqual(data["sectors"], 15269888)
        self.assertEqual(data["block_dev"], "/dev/mmcblk2")

    def test_no_emmc(self):
        with tempfile.TemporaryDirectory() as root:
            with mock.patch.object(h, "SYS", root):
                data = h.collect_emmc_sysfs()
        self.assertIsNone(data["device"])
        self.assertEqual(data["health"], {})


class TestExtcsdParsing(unittest.TestCase):
    EXTCSD_SAMPLE = (
        "Cache Size [CACHE_SIZE] is 8192 KiB\n"
        "Sector Count [SEC_COUNT: 0x00e90000]\n"
        "eMMC Life Time Estimation A [EXT_CSD_DEVICE_LIFE_TIME_EST_TYP_A]: 0x01\n"
        "eMMC Life Time Estimation B [EXT_CSD_DEVICE_LIFE_TIME_EST_TYP_B]: 0x01\n"
        "eMMC Pre EOL information [EXT_CSD_PRE_EOL_INFO]: 0x01\n"
        "Secure Removal Type [SECURE_REMOVAL_TYPE]: 0x09\n"
    )

    def test_parses_real_extcsd_layout(self):
        with mock.patch.object(h, "run_cmd",
                               return_value=(0, self.EXTCSD_SAMPLE)):
            data = h.collect_emmc_extcsd()
        self.assertTrue(data["available"])
        self.assertEqual(data["pre_eol_info_extcsd"], "0x01")
        self.assertEqual(data["life_est_type_a"], "0x01")
        self.assertEqual(data["life_est_type_b"], "0x01")
        self.assertEqual(data["cache_kib"], 8192)
        self.assertEqual(data["secure_removal_type"], "0x09")
        self.assertEqual(data["sector_count"], 0x00E90000)


class TestCollectDns(unittest.TestCase):
    def test_fixture(self):
        with tempfile.TemporaryDirectory() as root:
            _touch(os.path.join(root, "resolv.conf"),
                   "# comment\nnameserver 2400:3200::1\nnameserver 192.168.1.1\n")
            with mock.patch.object(h, "ETC", root):
                servers = h.collect_dns()
        self.assertEqual(servers, ["2400:3200::1", "192.168.1.1"])


class TestJournalPolicy(unittest.TestCase):
    def test_usage_parse(self):
        for text, expect in (
            ("Archived and active journals take up 4.0M in the file system.",
             4 * 1024 * 1024),
            ("Archived and active journals take up 4M in the file system.",
             4 * 1024 * 1024),
            ("Archived and active journals take up 4096.0K in the file system.",
             4 * 1024 * 1024),
        ):
            with mock.patch.object(h, "run_cmd", return_value=(0, text)):
                data = h.collect_journal_policy()
            self.assertEqual(data["disk_usage"], expect, text)

    def test_config_parse(self):
        with tempfile.TemporaryDirectory() as root:
            _touch(os.path.join(root, "systemd", "journald.conf"),
                   "[Journal]\n#Storage=auto\nStorage=persistent\n"
                   "SystemMaxUse=64M\n")
            with mock.patch.object(h, "ETC", root):
                data = h.collect_journal_policy()
        self.assertEqual(data["config"].get("Storage"), "persistent")
        self.assertEqual(data["config"].get("SystemMaxUse"), "64M")


class TestOtaState(unittest.TestCase):
    def test_present(self):
        with tempfile.TemporaryDirectory() as root:
            state = {"backend": "RawBootstateBackend",
                     "bootstate": {"action": "clear", "bootcount": 0,
                                   "upgrade_available": 0},
                     "stable": "6.18.55-eaidk310-wifi3"}
            _touch(os.path.join(root, "lib", "eaidk-ota", "state.json"),
                   json.dumps(state))
            with mock.patch.object(h, "VAR", root):
                data = h.collect_ota_state()
        self.assertTrue(data["present"])
        self.assertEqual(data["backend"], "RawBootstateBackend")
        self.assertEqual(data["boot_action"], "clear")
        self.assertEqual(data["diag_upgrade_available"], 0)

    def test_absent(self):
        with tempfile.TemporaryDirectory() as root:
            with mock.patch.object(h, "VAR", root):
                data = h.collect_ota_state()
        self.assertFalse(data["present"])


class TestCollectUsb(unittest.TestCase):
    def test_fixture_usb3(self):
        with tempfile.TemporaryDirectory() as root:
            # DWC3 platform device
            dwc3 = os.path.join(root, "bus", "platform", "devices", "ff600000.usb")
            os.makedirs(os.path.join(dwc3, "of_node"), exist_ok=True)
            _touch(os.path.join(dwc3, "of_node", "dr_mode"), "host\x00")
            _touch(os.path.join(dwc3, "driver"), "")  # plain file for islink mock
            
            # xHCI platform device
            xhci = os.path.join(root, "bus", "platform", "devices", "xhci-hcd.0.auto")
            os.makedirs(xhci, exist_ok=True)
            _touch(os.path.join(xhci, "driver"), "")

            # Regulator
            reg = os.path.join(root, "class", "regulator", "regulator.10")
            os.makedirs(reg, exist_ok=True)
            _touch(os.path.join(reg, "name"), "vcc_host_5v\n")
            _touch(os.path.join(reg, "state"), "enabled\n")

            # USB Root Hubs
            u1 = os.path.join(root, "bus", "usb", "devices", "usb1")
            os.makedirs(u1, exist_ok=True)
            _touch(os.path.join(u1, "speed"), "480\n")
            _touch(os.path.join(u1, "version"), " 2.00\n")
            _touch(os.path.join(u1, "product"), "xHCI Host Controller\n")

            u2 = os.path.join(root, "bus", "usb", "devices", "usb2")
            os.makedirs(os.path.join(u2, "2-0-1.0", "usb2-port1"), exist_ok=True)
            _touch(os.path.join(u2, "speed"), "5000\n")
            _touch(os.path.join(u2, "version"), " 3.00\n")
            _touch(os.path.join(u2, "product"), "xHCI Host Controller\n")
            _touch(os.path.join(u2, "2-0-1.0", "usb2-port1", "usb3_lpm_permit"), "u1_u2\n")

            # Onboard Hub 4-1
            hub4 = os.path.join(root, "bus", "usb", "devices", "4-1")
            os.makedirs(hub4, exist_ok=True)
            _touch(os.path.join(hub4, "idVendor"), "05e3\n")
            _touch(os.path.join(hub4, "idProduct"), "0608\n")
            _touch(os.path.join(hub4, "speed"), "480\n")
            _touch(os.path.join(hub4, "product"), "USB2.0 Hub\n")

            # Storage driver directory
            os.makedirs(os.path.join(root, "bus", "usb", "drivers", "usb-storage"), exist_ok=True)

            with mock.patch.object(h, "SYS", root), \
                 mock.patch.object(os.path, "islink", return_value=True), \
                 mock.patch.object(os, "readlink", side_effect=lambda p: "xhci-hcd" if "xhci" in p else "dwc3"):
                data = h.collect_usb()

        self.assertTrue(data["xhci"]["present"])
        self.assertEqual(data["xhci"]["driver"], "xhci-hcd")
        self.assertTrue(data["dwc3"]["present"])
        self.assertEqual(data["dwc3"]["dr_mode"], "host")
        self.assertEqual(data["dwc3"]["driver"], "dwc3")
        self.assertEqual(data["vbus_power"]["state"], "enabled")
        self.assertTrue(data["onboard_hub"]["present"])
        self.assertEqual(data["onboard_hub"]["device"]["idVendor"], "05e3")
        self.assertTrue(data["storage"]["usb_storage"])
        self.assertEqual(len(data["root_hubs"]), 2)
        self.assertEqual(data["verdict"], "READY_FOR_PHYSICAL_VALIDATION")

    def test_absent_usb(self):
        with tempfile.TemporaryDirectory() as root:
            with mock.patch.object(h, "SYS", root):
                data = h.collect_usb()
        self.assertFalse(data["xhci"]["present"])
        self.assertFalse(data["dwc3"]["present"])
        self.assertEqual(data["verdict"], "XHCI_NOT_READY")


class TestRender(unittest.TestCase):
    def test_nested(self):
        out = "\n".join(h.render({"a": 1, "b": {"c": [1, 2]}}))
        self.assertIn("a: 1", out)
        self.assertIn("b:", out)
        self.assertIn("- 1", out)


class TestFmtBytes(unittest.TestCase):
    def test_scales(self):
        self.assertEqual(h.fmt_bytes(512), "512.0B")
        self.assertEqual(h.fmt_bytes(2048), "2.0KiB")
        self.assertEqual(h.fmt_bytes(5 * 1024 * 1024), "5.0MiB")
        self.assertEqual(h.fmt_bytes(3 * 1024 ** 3), "3.0GiB")
        self.assertEqual(h.fmt_bytes(None), "?")


class TestWireGuardParsers(unittest.TestCase):
    PEER = "aGVsbG8="

    def test_joins_public_peer_views_and_age(self):
        peers = h.parse_wg_peers(
            handshakes=f"{self.PEER}\t1000\n", now=1042,
            transfers=f"{self.PEER}\t123\t456\n",
            endpoints=f"{self.PEER}\t127.0.0.1:51819\n",
            allowed=f"{self.PEER}\t0.0.0.0/0\n",
            keepalives=f"{self.PEER}\t25\n")
        self.assertEqual(len(peers), 1)
        p = peers[0]
        self.assertEqual(p["handshake_age_seconds"], 42)
        self.assertEqual((p["rx_bytes"], p["tx_bytes"]), (123, 456))
        self.assertEqual(p["endpoint"], "127.0.0.1:51819")
        self.assertEqual(p["allowed_ips"], ["0.0.0.0/0"])
        self.assertEqual(p["persistent_keepalive_seconds"], 25)
        self.assertNotIn("private", " ".join(p))

    def test_never_handshaked_is_not_fresh(self):
        peers = h.parse_wg_peers(handshakes=f"{self.PEER}\t0\n",
                                 transfers=f"{self.PEER}\t0\t148\n", now=9999)
        self.assertIsNone(peers[0]["latest_handshake_unix"])
        self.assertIsNone(peers[0]["handshake_age_seconds"])

    def test_policy_rule_is_exact_mark_and_table(self):
        own = "100: from all fwmark 0x66 lookup wgexit\n"
        self.assertTrue(h.parse_ip_rules(own))
        self.assertTrue(h.parse_ip_rules("100: from all fwmark 0x66 lookup 66\n"))
        self.assertFalse(h.parse_ip_rules("5210: from all fwmark 0x80000/0xff0000 lookup main\n"))
        self.assertFalse(h.parse_ip_rules("100: from all fwmark 0x660 lookup wgexit\n"))
        self.assertFalse(h.parse_ip_rules("100: from all fwmark 0x66 lookup main\n"))


class TestWireGuardCollect(unittest.TestCase):
    PEER = "aGVsbG8="
    NOW = 2000

    def _collect(self, healthy=True, policy=True):
        def fake(argv, timeout=20, root_ok=True):
            if argv[0] == "systemctl":
                return 0, "active\n" if argv[1] == "is-active" else "enabled\n"
            if argv[0] == "ip":
                if argv == ["ip", "-o", "-4", "addr", "show", "dev", "wg-eaidk"]:
                    return 0, "7: wg-eaidk    inet 10.66.0.2/24 scope global wg-eaidk\n"
                if argv[:3] == ["ip", "rule", "show"]:
                    return 0, ("0: from all lookup local\n100: from all fwmark 0x66 lookup wgexit\n"
                               if healthy and policy else "0: from all lookup local\n")
                if argv[-2:] == ["table", "wgexit"]:
                    return ((0, "default dev wg-eaidk scope link\n")
                            if healthy and policy else (0, ""))
                if argv == ["ip", "-4", "route", "show", "default"]:
                    return 0, "default via 172.31.180.33 dev eth0 metric 1002\n"
            if argv[:2] == ["wg", "show"]:
                field = argv[-1]
                if field == "public-key":
                    return 0, "server-public\n"
                if field == "listen-port":
                    return 0, "51820\n"
                if field == "latest-handshakes":
                    return 0, f"{self.PEER}\t{self.NOW - 25 if healthy else 0}\n"
                if field == "transfer":
                    return 0, f"{self.PEER}\t1000\t2000\n"
                if field == "endpoints":
                    return 0, f"{self.PEER}\t127.0.0.1:51819\n"
                if field == "allowed-ips":
                    return 0, f"{self.PEER}\t0.0.0.0/0\n"
                if field == "persistent-keepalive":
                    return 0, f"{self.PEER}\t25\n"
            if argv[:3] == ["nft", "list", "table"]:
                return (0 if healthy and policy else 1), ""
            return 1, ""
        with mock.patch.object(h, "run_cmd", side_effect=fake), \
                mock.patch.object(h, "_is_root", return_value=True):
            return h.collect_wireguard(now=self.NOW)

    def test_diagnostics_allowlist_and_expiry(self):
        sample = 'leaf_expiry=tomorrow\nexpiry_warning_30d=1\ntcp_1=cubic cwnd:3\nother=redacted'
        with mock.patch.object(h, '_is_root', return_value=True), \
                mock.patch.object(h, 'run_cmd', return_value=(1, sample)):
            self.assertEqual(h.wg_diagnostics(), {'exit_code': 1, 'leaf_expiry': 'tomorrow',
                             'expiry_warning_30d': '1', 'tcp_1': 'cubic cwnd:3'})

    def test_unprivileged_diagnostics_do_not_probe(self):
        with mock.patch.object(h, '_is_root', return_value=False), mock.patch.object(h, 'run_cmd') as run:
            self.assertEqual(h.wg_diagnostics(), {'permission_required': True})
            run.assert_not_called()

    def test_active_egress_with_fresh_handshake(self):
        data = self._collect()
        self.assertTrue(data["available"])
        self.assertEqual(data["addresses"], ["10.66.0.2/24"])
        self.assertEqual(data["listening_port"], 51820)
        self.assertTrue(data["peers"][0]["fresh"])
        self.assertEqual(data["egress"]["state"], "active")
        self.assertTrue(data["egress"]["fwmark_rule_present"])
        self.assertFalse(data["permission_required"])
        self.assertNotIn("private_key", " ".join(data.keys()))
        self.assertNotIn("private_key", " ".join(data["peers"][0].keys()))

    def test_unhealthy_without_policy_is_original_fallback(self):
        data = self._collect(healthy=False, policy=False)
        self.assertFalse(data["peers"][0]["fresh"])
        self.assertEqual(data["egress"]["state"], "original-ipv4-fallback")
        self.assertFalse(data["egress"]["fwmark_rule_present"])
        self.assertIsNone(data["egress"]["default_route"])
        self.assertEqual(len(data["egress"]["main_default_routes"]), 1)

    def test_unprivileged_egress_is_unknown_not_false_pass(self):
        def fake(argv, timeout=20, root_ok=True):
            if argv[:2] == ["wg", "show"]:
                return 1, ""
            if argv[0] == "systemctl":
                return 0, "inactive\n" if argv[1] == "is-active" else "enabled\n"
            return 1, ""
        with mock.patch.object(h, "run_cmd", side_effect=fake), \
                mock.patch.object(h, "_is_root", return_value=False):
            data = h.collect_wireguard()
        self.assertFalse(data["available"])
        self.assertTrue(data["permission_required"])
        self.assertIsNone(data["egress"]["nft_table_present"])
        self.assertEqual(data["egress"]["state"], "degraded-or-unknown")

    def test_cli_json_wireguard(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = h.main(["wireguard", "--json"])
        self.assertEqual(rc, 0)
        data = json.loads(buf.getvalue())
        self.assertIn("wireguard", data)
        self.assertIn("failed_units", data)


class TestCli(unittest.TestCase):
    def test_json_status(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = h.main(["status", "--json"])
        self.assertEqual(rc, 0)
        data = json.loads(buf.getvalue())
        self.assertIn("identity", data)
        self.assertIn("memory", data)
        self.assertIn("zram", data)
        self.assertIn("failed_units", data)

    def test_json_usb(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            rc = h.main(["usb", "--json"])
        self.assertEqual(rc, 0)
        data = json.loads(buf.getvalue())
        self.assertIn("identity", data)
        self.assertIn("usb", data)
        self.assertIn("xhci", data["usb"])
        self.assertIn("root_hubs", data["usb"])
        self.assertIn("verdict", data["usb"])


if __name__ == "__main__":
    unittest.main()
