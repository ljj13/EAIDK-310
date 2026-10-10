"""Unit tests for EAIDK-310 USB 3.0 subsystem, DTS invariants, and kernel config."""

import json
from pathlib import Path
import unittest

REPO_ROOT = Path(__file__).resolve().parents[1]
KERNEL_WIFI3 = REPO_ROOT / "kernel" / "linux-6.18.55-eaidk310-wifi3"


class DtsUsb3InvariantsTests(unittest.TestCase):
    def setUp(self):
        self.dts_path = KERNEL_WIFI3 / "dts" / "rk3328-eaidk-310.dts"
        self.assertTrue(self.dts_path.is_file(), f"Missing {self.dts_path}")
        self.dts_text = self.dts_path.read_text(encoding="utf-8")

    def test_dwc3_host_mode_configured(self):
        self.assertIn("&usbdrd3", self.dts_text)
        # Verify dr_mode = "host" and status = "okay"
        idx = self.dts_text.find("&usbdrd3 {")
        self.assertNotEqual(idx, -1)
        sub = self.dts_text[idx:idx + 150]
        self.assertIn('dr_mode = "host";', sub)
        self.assertIn('status = "okay";', sub)

    def test_usb2_phy_and_vbus_supply(self):
        self.assertIn("&u2phy", self.dts_text)
        self.assertIn("&u2phy_host", self.dts_text)
        self.assertIn("&u2phy_otg", self.dts_text)
        self.assertIn("vcc-host-5v-regulator", self.dts_text)
        self.assertIn("&gpio0 RK_PA2 GPIO_ACTIVE_LOW", self.dts_text)
        self.assertIn("regulator-always-on;", self.dts_text)
        self.assertIn("regulator-boot-on;", self.dts_text)

    def test_companion_controllers_host_mode(self):
        self.assertIn("&usb20_otg", self.dts_text)
        self.assertIn("&usb_host0_ehci", self.dts_text)
        self.assertIn("&usb_host0_ohci", self.dts_text)


class KernelConfigUsb3InvariantsTests(unittest.TestCase):
    def setUp(self):
        self.cfg_path = KERNEL_WIFI3 / "config" / "eaidk310-6.18.55-wifi3.config"
        self.assertTrue(self.cfg_path.is_file(), f"Missing {self.cfg_path}")
        self.cfg_text = self.cfg_path.read_text(encoding="utf-8")

    def test_xhci_and_dwc3_configs(self):
        self.assertIn("CONFIG_USB_XHCI_HCD=y\n", self.cfg_text)
        self.assertIn("CONFIG_USB_XHCI_PLATFORM=y\n", self.cfg_text)
        self.assertIn("CONFIG_USB_DWC3=y\n", self.cfg_text)
        self.assertIn("CONFIG_USB_DWC3_DUAL_ROLE=y\n", self.cfg_text)
        self.assertIn("CONFIG_USB_DWC3_OF_SIMPLE=y\n", self.cfg_text)

    def test_storage_and_uas_configs(self):
        self.assertIn("CONFIG_USB_STORAGE=y\n", self.cfg_text)
        self.assertIn("CONFIG_USB_UAS=m\n", self.cfg_text)
        self.assertIn("CONFIG_BLK_DEV_SD=y\n", self.cfg_text)
        self.assertIn("CONFIG_SCSI=y\n", self.cfg_text)

    def test_phy_and_filesystem_configs(self):
        self.assertIn("CONFIG_PHY_ROCKCHIP_INNO_USB2=y\n", self.cfg_text)
        self.assertIn("CONFIG_EXT4_FS=y\n", self.cfg_text)
        self.assertIn("CONFIG_VFAT_FS=y\n", self.cfg_text)


class BoardPortMatrixUsb3Tests(unittest.TestCase):
    def test_matrix_resolves_usb3(self):
        matrix_path = KERNEL_WIFI3 / "analysis" / "board-port-matrix.json"
        self.assertTrue(matrix_path.is_file(), f"Missing {matrix_path}")
        with matrix_path.open("r", encoding="utf-8") as fh:
            data = json.load(fh)
        entries = data.get("entries", [])
        usb3_entries = [e for e in entries if e.get("subsystem") == "usb3"]
        self.assertEqual(len(usb3_entries), 1)
        entry = usb3_entries[0]
        self.assertEqual(entry["legacy_path"], "/usb@ff600000")
        self.assertEqual(entry["upstream_label"], "&usbdrd3")
        self.assertIn("dr_mode = host", entry["properties"])
        self.assertIn("status = okay", entry["properties"])


class Usb3EvidenceContractTests(unittest.TestCase):
    def test_evidence_json_structure_and_verdicts(self):
        evidence_path = REPO_ROOT / "evidence" / "current" / "usb3-audit.json"
        self.assertTrue(evidence_path.is_file(), f"Missing {evidence_path}")
        with evidence_path.open("r", encoding="utf-8") as fh:
            data = json.load(fh)
        
        self.assertEqual(data["artifact"], "usb3-audit-acceptance")
        self.assertEqual(data["kernel_release"], "6.18.55-eaidk310-wifi3")
        self.assertEqual(data["hardware"]["usb3_controller"]["address"], "0xff600000")
        self.assertEqual(data["hardware"]["usb3_controller"]["driver"], "dwc3")
        self.assertEqual(data["xhci_host"]["driver"], "xhci-hcd")
        self.assertEqual(data["root_hubs"]["usb2"]["speed_mbps"], 5000)
        self.assertEqual(data["root_hubs"]["usb1"]["speed_mbps"], 480)
        self.assertEqual(data["onboard_devices"]["gl850_hub"]["idVendor"], "05e3")
        self.assertEqual(data["storage_subsystem"]["uas_driver"]["config"], "CONFIG_USB_UAS=m")

        verdicts = data["verdicts"]
        self.assertEqual(verdicts["USB3_CONTROLLER"], "PROVEN_HEALTHY")
        self.assertEqual(verdicts["USB3_PHY"], "PROVEN_HEALTHY")
        self.assertEqual(verdicts["DTS_STATUS"], "NO_CHANGE_NEEDED")
        self.assertEqual(verdicts["KERNEL_CONFIG"], "NO_CHANGE_NEEDED")
        self.assertEqual(verdicts["XHCI_STATUS"], "ACTIVE")
        self.assertEqual(verdicts["SUPERSPEED_ROOT_HUB"], "ENUMERATED_5000MBPS")
        self.assertEqual(verdicts["UAS_SUPPORT"], "AVAILABLE_MODULE")
        self.assertEqual(verdicts["DEVICE_TEST"], "NO_EXTERNAL_DEVICE_PRESENT")
        self.assertEqual(verdicts["REGRESSION"], "ALL_PASS")
        self.assertTrue(bool(verdicts["PHYSICAL_VALIDATION_PENDING"]))


if __name__ == "__main__":
    unittest.main()
