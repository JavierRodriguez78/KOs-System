#!/usr/bin/env python3
"""The learning in the NeuralNet tile (#479, kernel/docs/cpu_adaptive.md), in QEMU.

The tile's text is read back from QEMU screenshots: KOs draws it with its fixed
8x8 font (kernel/src/graphics/font8x8_basic.cpp), so each 8x8 cell is matched
against the glyphs. Each screenshot is kept as a PPM in the work folder.

1. A fresh disk, observing: nothing yet, and every line says so.
   `cpuadapt off`: stopped.
2. Made-up experiences, learning: the experiences kept and their share of the
   space, a training run in progress and done, the learned weights' version,
   a try of the rule's (a light program in front of a background load), the
   shadow evaluation's verdict and scores, the rule's and the model's
   proposals, and the model in charge.
3. With --baseline ISO: the desktop's input latency (p95, the mouse moving),
   with this tile and with the one of BASELINE, on the same disk.

usage: cpu_dock_test.py ISO SEED [--baseline ISO] [--cpus N] [--keep DIR]
"""
import argparse
import json
from pathlib import Path
import re
import statistics
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_learn as L  # noqa: E402
import cpu_model_collect as C  # noqa: E402
from cpu_learn_train_test import disk_with, p95s  # noqa: E402

wait = C.T.wait
ROOT = Path(__file__).resolve().parent.parent
STATUS = r"cpuadapt: result=\S+ .*agree=\d+"
LATENCY_SLACK = 1.5                   # p95 with the new tile, against the old one: as #476's check
TILES, GAP, MIN_W, MAX_W = 4, 8, 256, 416


def font():
    """The kernel's 8x8 glyphs, ASCII 32..127: bit i of row j is pixel (i, j)"""
    text = (ROOT / "kernel/src/graphics/font8x8_basic.cpp").read_text()
    rows = re.findall(r"\{((?:\s*0x[0-9A-Fa-f]{2}\s*,?){8})\}", text)
    assert len(rows) == 96, len(rows)
    glyphs = {}
    for i, row in enumerate(rows):
        bits = tuple(int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]{2}", row))
        glyphs.setdefault(bits, chr(32 + i))
    return glyphs


GLYPHS = font()


def ppm(path):
    data = path.read_bytes()
    parts = data.split(maxsplit=4)
    assert parts[0] == b"P6", parts[0]
    w, h = int(parts[1]), int(parts[2])
    return w, h, parts[4][-w * h * 3:]


class Shot:
    def __init__(self, path):
        self.path = path
        self.w, self.h, self.px = ppm(path)
        # The tile: the third from the left of four along the top (window_manager.cpp)
        tw = min((self.w - (TILES + 1) * GAP) // TILES, MAX_W)
        self.ox = self.w - 2 * (tw + GAP) + 1
        self.oy = GAP + 1
        self.tw = tw - 2
        self.bg = self.at(self.tw - 3, 100)                  # the tile's surface, an empty corner

    def at(self, x, y):
        i = ((self.oy + y) * self.w + self.ox + x) * 3
        return self.px[i:i + 3]

    def read(self, x, y, n):
        out = []
        for c in range(n):
            bits = []
            for j in range(8):
                v = 0
                for i in range(8):
                    if self.at(x + 8 * c + i, y + j) != self.bg:
                        v |= 1 << i
                bits.append(v)
            out.append(GLYPHS.get(tuple(bits), "?"))
        return "".join(out).rstrip()

    def text(self):
        """The header and the panel's seven lines, as the dock draws them"""
        net = self.tw * 48 // 100
        x = net + 2 + 4
        n = (self.tw - 4 - x) // 8
        lines = [self.read(7, 5, 10), self.read(111, 5, (self.tw - 111) // 8)]
        lines += [self.read(x, 18 + 12 * i, n) for i in range(7)]
        return lines


def shoot(d, work, name):
    path = work / f"{name}.ppm"
    d.q("screendump", filename=str(path))
    time.sleep(0.3)
    return Shot(path).text()


def until(d, work, name, check, what, seconds):
    """Screenshots until the tile shows what `check` wants"""
    last = []

    def ok():
        nonlocal last
        last = shoot(d, work, name)
        return check(last)
    try:
        wait(ok, what, seconds)
    except RuntimeError:
        raise RuntimeError(f"{what}: the tile shows {last}")
    return last


def status(d, args=""):
    line = d.command(f"cpuadapt {args}".strip(), STATUS, 1.0)
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


def has(lines, *words):
    return all(any(w in line for line in lines) for w in words)


def empty(iso, seed, work, cpus):
    r = {}
    with C.Desktop(iso, seed, work, cpus, mode="observe") as d:
        r["empty"] = until(d, work, "1-empty", lambda t: t[0] == "NEURAL NET" and t[1] == "OBSERVING",
                           "the tile observing", 60)
        status(d, "off")
        r["stopped"] = until(d, work, "2-stopped", lambda t: t[1] == "STOPPED", "the tile stopped", 30)
    return r


def learning(iso, image, work, cpus):
    r = {}
    with C.Desktop(iso, image, work, cpus, mode="learn") as d:
        r["learning"] = until(d, work, "3-learning", lambda t: t[1] == "LEARNING" and t[2].startswith("EXP "),
                              "the tile learning", 60)
        status(d, "train")
        r["training"] = until(d, work, "4-training", lambda t: t[3].startswith("TRAINING "), "a run in the tile", 120)
        r["trained"] = until(d, work, "5-trained", lambda t: t[4].startswith("WEIGHTS V"), "the learned weights", 900)
        # A try: a light program in front of a background load (as cpu_learn_test.py)
        start = len(d.stat_lines())
        d.command("cpustat record 900", r"cpustat-stream: .*")
        d.typ(C.SMALL)
        wait(lambda: any(x["frames"] for x in d.stats(start)[-2:]), "the program's frames", 40)
        shells = d.log().count("Threaded shell created")
        d.click(*C.NEW_TERMINAL)
        wait(lambda: d.log().count("Threaded shell created") > shells, "a new terminal", 20)
        d.command("cpuload 1 900", r"cpuload: \d+ background .*")
        d.click(*C.PROGRAM_BUTTON)
        wait(lambda: "CPU adaptive service: tried" in d.log(), "a try", 720)
        r["tried"] = until(d, work, "6-tried", lambda t: t[8].startswith("LAST ") and "TRY" in t[8],
                           "the try in the tile", 30)
        # The shadow evaluation, typed in the terminal behind the program
        d.click(*C.NEW_TERMINAL)
        time.sleep(3)
        at = len(d.log())
        deadline = time.time() + 600
        while time.time() < deadline:
            status(d, "shadow")
            wait(lambda: "CPU shadow evaluation:" in d.log()[at:], "an evaluation", 60)
            if "waiting" not in d.log()[at:].split("CPU shadow evaluation:")[-1].split("\n")[0]:
                break
            at = len(d.log())
            time.sleep(45)
        r["shadow"] = until(d, work, "7-shadow", lambda t: t[6].startswith("ERR M"), "the scores in the tile", 30)
        status(d, "active model")
        r["model"] = until(d, work, "8-model", lambda t: t[1] == "MODEL IN CHARGE", "the model in charge", 30)
    return r


def latency(iso, image, work, cpus, seconds=60):
    with C.Desktop(iso, image, work, cpus, mode="learn") as d:
        d.command("cpustat record 300", r"cpustat-stream: .*")
        d.start_mouse()
        time.sleep(10)
        start = len(d.stat_lines())
        time.sleep(seconds)
        return p95s(d.stats(start))


def run(iso, seed, baseline, work, cpus):
    r = {}
    (work / "empty").mkdir()
    r.update(empty(iso, seed, work / "empty", cpus))
    folder = work / "exp"
    L.synth(folder, 479)
    image = disk_with(seed, work, folder)
    (work / "learn").mkdir()
    r.update(learning(iso, image, work / "learn", cpus))
    if baseline:
        for name, which in (("old", baseline), ("new", iso)):
            (work / name).mkdir()
            r[f"p95_{name}"] = latency(which, image, work / name, cpus)
    return r


def check(r):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    e = r["empty"]
    expect(e[0] == "NEURAL NET" and e[1] == "OBSERVING", f"header: {e}")
    expect(e[2] in ("EXP: NONE YET",) or re.fullmatch(r"EXP \d+ \d+%", e[2]), f"experiences: {e}")
    expect(e[3] in ("TRAIN: NOT YET", "TRAIN: NO DATA") and e[4] == "WEIGHTS: TEST" and e[5] == "SHADOW: NO MODEL"
           and e[6] == "ERR: NONE YET" and e[8] == "NO CHANGE YET", f"nothing yet: {e}")
    expect(r["stopped"][1] == "STOPPED" and re.fullmatch(r"RULE - +MODEL -", r["stopped"][7]), f"stopped: {r['stopped']}")
    t = r["learning"]
    expect(re.fullmatch(r"EXP \d+ \d+%", t[2]) and t[4] == "WEIGHTS: TEST", f"learning: {t}")
    expect(re.fullmatch(r"TRAINING \d+%", r["training"][3]), f"training: {r['training']}")
    w = r["trained"]
    expect(w[3] == "TRAINED 1X" and w[4] == "WEIGHTS V1" and w[5] in ("SHADOW: NONE YET", "SHADOW: WAITING"),
           f"trained: {w}")
    expect(re.fullmatch(r"LAST [-+]5 TRY \d+S", r["tried"][8]), f"try: {r['tried']}")
    s = r["shadow"]
    expect(re.fullmatch(r"SHADOW (WIN|TIE|LOSS) \d+/\d+", s[5]) and re.fullmatch(r"ERR M\d\.\d\d R\d\.\d\d", s[6]),
           f"shadow: {s}")
    expect(re.fullmatch(r"RULE ([-+]?\d+|-) +MODEL ([-+]?\d+|-)", s[7]), f"proposals: {s}")
    expect(r["model"][1] == "MODEL IN CHARGE", f"model: {r['model']}")
    for name in ("empty", "stopped", "learning", "training", "trained", "tried", "shadow", "model"):
        print(f"{name:9}| " + " | ".join(r[name]))
    if "p95_old" in r:
        old, new = r["p95_old"], r["p95_new"]
        expect(old and new, "no latency samples")
        if old and new:
            mo, mn = statistics.median(old), statistics.median(new)
            print(f"input p95, median: {mo / 1000:.1f} ms with the old tile, {mn / 1000:.1f} ms with the new one")
            expect(mn <= mo * LATENCY_SLACK + 5000, f"input p95 {mn / 1000:.1f} ms, {mo / 1000:.1f} ms before")
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("iso", type=Path)
    ap.add_argument("seed", type=Path)
    ap.add_argument("--baseline", type=Path, help="an ISO with the tile before #479")
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--keep", type=Path)
    args = ap.parse_args()
    if args.keep:
        args.keep.mkdir(parents=True, exist_ok=True)
        r = run(args.iso, args.seed, args.baseline, args.keep, args.cpus)
    else:
        with tempfile.TemporaryDirectory(prefix="kos-dock-test-") as work:
            r = run(args.iso, args.seed, args.baseline, Path(work), args.cpus)
    if args.json:
        args.json.write_text(json.dumps(r, indent=1) + "\n")
    problems = check(r)
    for p in problems:
        print("FAIL:", p)
    print("cpu dock: " + ("FAIL" if problems else "PASS"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
