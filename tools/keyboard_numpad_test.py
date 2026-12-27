#!/usr/bin/env python3
"""The numeric keypad in QEMU (kernel/docs/keyboard.md#the-numeric-keypad).

One text-mode boot on a copy of the seed disk:

1. Num Lock is on from the start: the keypad's 0-9 . / * - + type their
   characters at the shell's prompt, and its Enter runs the line; the grey
   Up still brings the line back.
2. Num Lock pressed: it is off. The keypad's 8 is Up (the line run before
   comes back) and its 1 2 3 4 5 6 7 9 0 . type nothing.
3. Shift held with Num Lock off: the keypad gives digits again.
4. Num Lock pressed again: digits.

usage: keyboard_numpad_test.py ISO SEED
"""
import argparse
from pathlib import Path
import shutil
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from keyboard_layout_test import boot  # noqa: E402

DIGITS = ["kp_1", "kp_2", "kp_3", "kp_decimal", "kp_4", "kp_5", "kp_6", "kp_7", "kp_8", "kp_9", "kp_0"]
OPS = ["kp_divide", "kp_multiply", "kp_subtract", "kp_add"]


def prompt_line(screen):
    line = [ln for ln in screen().splitlines() if ln.startswith("root@kos:")][-1]
    rest = line[len("root@kos:"):]
    for mark in ("# ", "$ "):
        if mark in rest:
            return rest.split(mark, 1)[1]
    return ""                                          # an empty line: "root@kos:/#", stripped


def steps(q, key, screen, click, log):
    def typed():
        time.sleep(0.6)
        return prompt_line(screen)

    def expect(what, want):
        got = typed()
        if got != want:
            raise RuntimeError(f"{what}: the prompt shows {got!r}, expected {want!r}")

    # 1. on: digits and operators, keypad Enter runs the line
    for k in ("e", "c", "h", "o", "spc", *DIGITS, *OPS):
        key(k)
    expect("Num Lock on", "echo 123.4567890/*-+")
    key("kp_enter")
    time.sleep(0.8)
    if "123.4567890/*-+" not in [ln.rstrip() for ln in screen().splitlines()]:
        raise RuntimeError("the keypad's Enter did not run the line:\n" + screen())
    print("Num Lock on: the keypad types 0-9 . / * - + and its Enter runs the line", flush=True)

    # the grey Up still works with Num Lock on (keyboards wrap it in a fake Shift)
    key("up")
    expect("Num Lock on, grey Up", "echo 123.4567890/*-+")
    for _ in range(len("echo 123.4567890/*-+")):
        key("backspace")
    expect("cleared", "")
    print("Num Lock on: the grey arrows still move", flush=True)

    # 2. off: no digits; 8 is Up
    key("num_lock")
    for k in DIGITS:
        if k != "kp_8":
            key(k)
    expect("Num Lock off, digits", "")
    key("kp_8")
    expect("Num Lock off, 8 = Up", "echo 123.4567890/*-+")
    print("Num Lock off: no digits; the keypad's 8 is Up (history)", flush=True)

    # clear the line (the keypad's . is Delete now, at the end it deletes nothing)
    for _ in range(len("echo 123.4567890/*-+")):
        key("backspace")
    expect("cleared", "")

    # 3. Shift swaps: digits while Num Lock is off
    for k in ("kp_4", "kp_2"):
        q("send-key", keys=[{"type": "qcode", "data": n} for n in ("shift", k)], **{"hold-time": 45})
        time.sleep(0.15)
    expect("Num Lock off, Shift", "42")
    print("Num Lock off with Shift: digits", flush=True)

    # 4. on again
    key("num_lock")
    key("kp_7")
    expect("Num Lock on again", "427")
    print("Num Lock on again: digits", flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-numpad-") as tmp:
        work = Path(tmp)
        disk = work / "disk.img"
        shutil.copyfile(a.seed.resolve(strict=True), disk)
        boot(a.iso.resolve(strict=True), disk, work, True, steps)
    print("Keyboard numpad: PASS")


if __name__ == "__main__":
    main()
