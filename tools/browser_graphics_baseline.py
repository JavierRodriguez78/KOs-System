#!/usr/bin/env python3
"""Measure a protected gfxdemo launch, not browser rendering."""
import os
from pathlib import Path
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import run


class Reference:
    def prepare(self, _disk, _temp):
        pass

    def qemu_args(self, _temp):
        # The harness defaults to -nic none.
        return []

    def exercise(self, shot, _qmp, type_text, key):
        marker = bytes.fromhex("ff8020") * 12
        if marker in shot()[2]:
            raise RuntimeError("baseline marker already visible at launch")
        type_text("gfxdemo")
        started = time.monotonic()
        key("ret")
        wait(lambda: marker in shot()[2], "first visible gfxdemo frame", 20)
        elapsed = (time.monotonic() - started) * 1000
        print(f'{os.environ["KOS_QEMU_CPUS"]} vCPU, gfxdemo visible: {elapsed:.0f} ms',
              flush=True)


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: browser_graphics_baseline.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cores in ("1", "4"):
        os.environ["KOS_QEMU_CPUS"] = cores
        for _ in range(3):
            with tempfile.TemporaryDirectory(prefix="kos-web-ref-") as work:
                run(iso, seed, True, Path(work), scenario=Reference())


if __name__ == "__main__":
    main()
