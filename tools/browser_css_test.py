#!/usr/bin/env python3
"""Exercise the actual cascade and HTML attributes from a Ring 3 ELF."""
import os
from pathlib import Path
import sys
import tempfile

sys.dont_write_bytecode = True
from browser_runtime_test import Probe, build
from context_menu_test import wait
from shell_scrollback_test import run


class CssProbe(Probe):
    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        type_text("run-kcc-user /home/users/0/css.uelf")
        key("ret")
        try:
            wait(lambda: "WEB CSS PASS" in screen(), "protected CSS corpus", 30)
        except RuntimeError as err:
            raise RuntimeError(screen()) from err


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: browser_css_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-web-css-") as work:
        root = Path(work)
        for name in ("first", "second"):
            (root / name).mkdir()
        binary = root / "first/css.uelf"
        first = build(binary, "web_css_probe.c", ("web_css.c", "web_dom.c"))
        if first != build(root / "second/css.uelf", "web_css_probe.c", ("web_css.c", "web_dom.c")):
            raise RuntimeError("Non-reproducible CSS ELF")
        print(f"Static i386 CSS probe: {len(first)} bytes, no unresolved symbols", flush=True)
        for cpu in ("1", "4"):
            os.environ["KOS_QEMU_CPUS"] = cpu
            with tempfile.TemporaryDirectory(prefix="kos-css-vm-") as vm:
                run(iso, seed, False, Path(vm), scenario=CssProbe(binary))
            print(f"Protected CSS: PASS ({cpu} vCPU)", flush=True)
