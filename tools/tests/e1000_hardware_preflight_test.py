#!/usr/bin/env python3
from pathlib import Path
import re
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import e1000_hardware_preflight as preflight


class HardwarePreflightTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def device(self, slot, vendor, product, device_class="0x020000", rev="0x03"):
        path = self.root / slot
        path.mkdir()
        for attr, value in (("class", device_class), ("vendor", vendor),
                            ("device", product), ("revision", rev)):
            (path / attr).write_text(value + "\n", encoding="ascii")
        return path

    def test_candidate_only_reads_relevant_host_link(self):
        path = self.device("0000:01:02.0", "0x8086", "0x100f")
        self.device("0000:02:00.0", "0x10ec", "0x8168")
        self.device("0000:03:00.0", "0x8086", "0x10d3")
        self.device("0000:04:00.0", "0x8086", "0x100e", "0x040000")
        interface = path / "net" / "enx001122334455"
        interface.mkdir(parents=True)
        for attr, val in (("carrier", "1"), ("speed", "1000"), ("duplex", "full"),
                          ("mtu", "1500"), ("address", "00:11:22:33:44:55")):
            (interface / attr).write_text(val, encoding="ascii")
        self.assertEqual(preflight.inventory(self.root), [{
            "pci_slot": "0000:01:02.0", "pci_id": "8086:100f", "revision": "03",
            "model": "82545EM",
            "host_links": [{"carrier": "up", "speed_mbps": 1000, "duplex": "full", "mtu": 1500}],
        }])

    def test_link_down_and_unbound_are_not_reported_as_working(self):
        path = self.device("0000:01:02.0", "0x8086", "0x1004", rev="unknown")
        interface = path / "net" / "test0"
        interface.mkdir(parents=True)
        (interface / "carrier").write_text("0", encoding="ascii")
        (interface / "speed").write_text("1000", encoding="ascii")
        self.device("0000:02:02.0", "0x8086", "0x100e")
        down, unbound = preflight.inventory(self.root)
        self.assertIsNone(down["revision"])
        self.assertEqual(down["host_links"], [
            {"carrier": "down", "speed_mbps": None, "duplex": None, "mtu": None}])
        self.assertEqual(unbound["host_links"], [])

    def test_empty_inventory(self):
        self.assertEqual(preflight.inventory(self.root), [])

    def test_pci_ids_match_kernel(self):
        header = (Path(__file__).resolve().parents[2] /
                  "kernel/include/drivers/net/e1000/e1000_consts.hpp")
        values = header.read_text(encoding="utf-8")
        devices = {int(value, 16) for value in re.findall(r"PCI_DEVICE_\w+ = (0x[0-9A-Fa-f]+)", values)}
        self.assertEqual(set(preflight.MODELS), devices)
        self.assertIn(f"PCI_VENDOR_INTEL = 0x{preflight.INTEL:04X}", values)


if __name__ == "__main__":
    unittest.main()
