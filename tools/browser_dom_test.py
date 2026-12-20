#!/usr/bin/env python3
"""Verify the bounded HTML corpus and measure it inside protected KOs."""
import os
from pathlib import Path
import re
import sys
import tempfile

sys.dont_write_bytecode = True
from browser_runtime_test import Probe, build
from context_menu_test import wait
from shell_scrollback_test import run


class DomProbe(Probe):
    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        type_text("run-kcc-user /home/users/0/dom.uelf")
        key("ret")
        try:
            display = wait(lambda: (s if "WEB DOM PASS" in (s := screen()) else None),
                           "protected DOM corpus", 30)
        except RuntimeError as err:
            raise RuntimeError(screen()) from err
        for label in ("DOM 1000 PARSES US", "DOM STRUCT BYTES", "DOM SAMPLE BYTES", "WEB DOM PASS"):
            match = re.search(re.escape(label) + r" (\d+)", display)
            if not match:
                raise RuntimeError(f"No {label}: {display}")
            print(f"{label} {match.group(1)}", flush=True)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: browser_dom_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-web-dom-") as work:
        root = Path(work)
        for name in ("first", "second"):
            (root / name).mkdir()
        binary = root / "first/dom.uelf"
        first = build(binary, "web_dom_probe.c", ("web_dom.c",))
        if first != build(root / "second/dom.uelf", "web_dom_probe.c", ("web_dom.c",)):
            raise RuntimeError("Non-reproducible DOM ELF")
        print(f"Static i386 DOM probe: {len(first)} bytes, no unresolved symbols", flush=True)
        for cpu in ("1", "4"):
            os.environ["KOS_QEMU_CPUS"] = cpu
            with tempfile.TemporaryDirectory(prefix="kos-dom-vm-") as vm:
                run(iso, seed, False, Path(vm), scenario=DomProbe(binary))
            print(f"Protected DOM: PASS ({cpu} vCPU)", flush=True)
