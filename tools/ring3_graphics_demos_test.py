#!/usr/bin/env python3
"""Exercise the actual protected commands and C examples in a disposable QEMU."""
import os
from pathlib import Path
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from shell_scrollback_test import glyph_text_origin, run
from context_menu_test import wait


def exercise(shot, q, type_text, key):
    def command(line):
        time.sleep(0.35)
        type_text(line)
        key("ret")
        time.sleep(0.35)

    def color(rgb, count=12):
        width, _, pixels = shot()
        needle = bytes.fromhex(rgb) * count
        at = pixels.find(needle)
        while at >= 0:
            if at % 3 == 0:
                return at // 3 % width, at // 3 // width
            at = pixels.find(needle, at + 1)
        return None

    def click(x, y, button="left"):
        w, h, _ = shot()
        q("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (w - 1))}},
            {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (h - 1))}}])
        time.sleep(0.15)
        for down in (True, False):
            q("input-send-event", events=[{"type": "btn", "data": {"button": button, "down": down}}])
            time.sleep(0.18)

        q("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": 0}},
            {"type": "abs", "data": {"axis": "y", "value": 0}}])
        time.sleep(0.1)

    def shown(content, seconds=20):
        return wait(lambda: glyph_text_origin(shot(), content), content, seconds)

    command("gfxtest")
    shown("0 failed")
    print("gfxtest: window checks passed")
    wait(lambda: not color("ffff00", 32), "gfxtest cleaned up its windows")

    command("gfxdemo")
    x, y = wait(lambda: color("ff8020"), "drawn gfxdemo square", 30)
    q("send-key", keys=[{"type": "qcode", "data": "right"}], **{"hold-time": 500})
    wait(lambda: (p := color("ff8020")) and p[0] > x + 5, "square responds to keyboard")
    x, y = color("ff8020")
    click(x + 4, y + 4, "right")
    wait(lambda: color("293950", 36), "context menu presented")
    key("esc")
    wait(lambda: not color("293950", 36), "Escape dismisses the menu, not the demo")
    assert color("ff8020")

    # Leave the first process alive, start the 3D demo in a different shell.
    tx, ty = wait(lambda: color("5eead4", 115), "terminal tab bar")
    click(tx + 126, ty - 10)
    wait(lambda: (p := color("5eead4", 115)) and p[0] == tx + 116, "second terminal tab")
    command("cube3d")
    wait(lambda: color("ecece2", 7), "textured CPU cube", 35)
    key("t")
    wait(lambda: not color("ecece2", 7), "texture toggle in the focused cube only")
    key("esc")
    shown("renderer CPU")
    click(tx + 15, ty - 10)
    wait(lambda: (p := color("5eead4", 115)) and p[0] == tx, "first shell")
    # The first demo still owns its window. Closing the cube did not stop it.
    wait(lambda: color("ff8020"), "first demo survives Escape in the cube")
    px, py = color("ff8020")
    click(px + 5, py + 5)
    gx, gy = wait(lambda: color("20c040", 260), "gfxdemo focused border")
    click(gx + 310, gy - 11)  # close button in the title bar
    shown("closed cleanly")
    shown("close requests 1")
    wait(lambda: not color("ff8020"), "gfxdemo window gone after exiting")

    command("/bin/gfxdemo.elf")
    shown("Ring 0 programs are disabled")
    command("cube3d --hardware")
    shown("no renderer")
    print("gfxdemo/cube3d: renderer and isolated focus passed")

    command("mkdir -p /home/users/0")
    command("cd /home/examples")
    command("kcc-user --project -o /home/users/0/ventana.uelf ./ventana.c")
    shown("ventana.uelf (", 90)
    command("run-kcc-user /home/users/0/ventana.uelf")
    wait(lambda: color("e63c28"), "ventana.c drew the red square", 35)
    key("esc")
    shown("fotogramas.")
    wait(lambda: not color("e63c28"), "ventana.c closed")
    print("ventana.c: compiled and ran inside KOs")

    command("kcc-user --project -o /home/users/0/cubo.uelf ./cubo.c")
    shown("cubo.uelf (", 110)
    command("run-kcc-user /home/users/0/cubo.uelf")
    # The dark-blue background is shared; wait for distinctive pale texels.
    wait(lambda: color("f0f0e6", 5),
         "cubo.c drew its textured cube", 35)
    key("esc")
    shown("fotogramas en")
    print("Ring 3 graphics: PASS (three commands, two C examples, input and cleanup)")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: ring3_graphics_demos_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in ([os.environ["KOS_QEMU_CPUS"]] if "KOS_QEMU_CPUS" in os.environ else ["1", "4"]):
        os.environ["KOS_QEMU_CPUS"] = cpus
        with tempfile.TemporaryDirectory(prefix="kos-gfx-demo-") as work:
            run(iso, seed, True, Path(work), graphics_demos=True)
        print(f"Graphics demos checked at {cpus} vCPU")
