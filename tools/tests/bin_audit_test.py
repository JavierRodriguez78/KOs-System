#!/usr/bin/env python3
"""Independent negative checks for BIN audit parsing and immutable ELF matching."""
from pathlib import Path
import struct
import sys
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import bin_audit as audit


class BinAuditTests(unittest.TestCase):
    def elf(self):
        image = bytearray(256)
        struct.pack_into("<16sHHIIIIIHHHHHH", image, 0,
                         b"\x7fELF\x01\x01\x01" + b"\0"*9,
                         2, 3, 1, 0x1000, 52, 0, 0, 52, 32, 1, 0, 0, 0)
        struct.pack_into("<8I", image, 52, 1, 0, 0x1000, 0x1000, 256, 256, 5, 4096)
        return image

    def test_inventory(self):
        manifest, aliases, routes, apps, refs, _ = audit.inventory()
        self.assertEqual(len(manifest), 53)
        self.assertEqual(len(apps), 34)
        self.assertEqual(len(routes), 95)
        self.assertEqual(len(aliases), 3)
        self.assertEqual(manifest["logs"].path, "/bin/logs.uelf")
        self.assertEqual(manifest["logs"].capability, "LogRead")
        self.assertEqual(routes["logs"], "AUTO")
        self.assertEqual(manifest["webserver"].path, "/bin/webserver.uelf")
        self.assertEqual(manifest["webserver"].capability, "TcpServer")
        self.assertEqual(manifest["webserver"].enabled, "PortcheckEnabled")
        self.assertEqual(len({entry.image for entry in manifest.values()}), len(manifest))
        self.assertTrue(all(entry.image in refs for entry in manifest.values()))
        self.assertEqual(set(audit.TESTS), audit.ORIGINAL)

    def test_statuses(self):
        for gui in (False, True):
            for disabled in (False, True):
                for root in (False, True):
                    state = audit.expected_help(gui, disabled, root)
                    self.assertEqual(len(state), 95)
                    self.assertEqual(state["dir"], "Alias /bin (Ring 3)")
                    self.assertEqual(state["cls"], "Alias interno de consola")
                    self.assertEqual(state["su"], "Solo otra consola" if gui else "Instalado /bin (Ring 3)")
                    self.assertEqual(state["sshd"], "No implementado (aviso)")
                    self.assertEqual(state["logs"],
                        "Instalado /bin (Ring 3)" if root else "Requiere root")
                    # Any user may run it; the kernel decides each listen by UID
                    self.assertEqual(state["webserver"],
                        "Deshabilitado en esta imagen" if disabled else "Instalado /bin (Ring 3)")
                    self.assertEqual(state["portcheck"],
                        "Deshabilitado en esta imagen" if disabled else
                        "Requiere root" if not root else "Instalado /bin (Ring 3)")

    def test_header_rejects_non_i386(self):
        elf = self.elf()
        for delta in ((4, 2), (5, 2), (16, 3), (18, 62)):
            bad = bytearray(elf)
            bad[delta[0]] = delta[1]
            with self.assertRaises(ValueError):
                audit.elf_header(bad)
        with self.assertRaises(ValueError):
            audit.elf_header(elf[:32])

    def test_embedded_bounds(self):
        elf = self.elf()
        self.assertEqual(audit.embedded_image(elf, {"a": 0x1080, "b": 0x10c0}, "a", "b"),
                         elf[128:192])
        for start, end in ((0x1000, 0x1010), (0x10e0, 0x1120), (0xff0, 0x1040)):
            with self.assertRaises(ValueError):
                audit.embedded_image(elf, {"a": start, "b": end}, "a", "b")

    def test_wrong_load_segment(self):
        elf = self.elf()
        struct.pack_into("<I", elf, 52, 4)
        with self.assertRaises(ValueError):
            audit.embedded_image(elf, {"a": 0x1080, "b": 0x10c0}, "a", "b")


if __name__ == "__main__":
    unittest.main()
