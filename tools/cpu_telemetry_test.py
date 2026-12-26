#!/usr/bin/env python3
"""CPU telemetry in QEMU (#80, kernel/docs/cpu_telemetry.md).

Boots KOs (protected mode) on a copy of the seed disk, opens a terminal and,
while QMP moves the mouse a fixed number of times a second (input the
desktop must handle), takes samples with `cpustat`: first at rest, then
during `cpuload` (background threads, one per CPU). Checks units, windows,
the background counters, the input latency and the sampler's cost, and
prints both sets side by side.

During the load it also runs `cpumodel test`, the CPU model's self-check
(#79, kernel/docs/cpu_model.md): the same reference vectors the host tests
use, computed in KOs on the x87 FPU while the terminal thread is preempted.

usage: cpu_telemetry_test.py ISO SEED [--cpus N] [--json FILE]
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import kos_keys

W, H = 1280, 800
MOVES_PER_S = 10


def wait(check, what, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(0.25)
    raise RuntimeError(f"timed out: {what}")


def completed_serial(text):
    """Serial writes are observable byte by byte. An unfinished tail is not a result."""
    end = text.rfind("\n")
    return text[:end + 1] if end >= 0 else ""


def serial_matches(pattern, text):
    return re.findall(pattern, completed_serial(text))


def parse(lines):
    samples = []
    for line in lines:
        fields = dict(kv.split("=", 1) for kv in line.split() if "=" in kv)
        samples.append({k: (None if v in ("-", "none") else float(v) if "." in v else int(v))
                        for k, v in fields.items()})
    return samples


def adapt_mode(disk, mode):
    """Sets cpuadapt.mode in the disk's /etc/services.cfg (#475). KOs learns by
    default, the rule in charge of the quota: tests that drive the quota by hand
    boot it only observing."""
    cfg = Path(str(disk) + ".services.cfg")
    env = dict(os.environ, MTOOLS_NO_VFAT="1")
    subprocess.run(["mcopy", "-n", "-o", "-i", str(disk), "::/ETC/SERVICES.CFG", str(cfg)], check=True, env=env)
    text = cfg.read_text()
    if "cpuadapt.mode=learn" not in text:
        raise RuntimeError("the seed's SERVICES.CFG has no cpuadapt.mode=learn")
    cfg.write_text(text.replace("cpuadapt.mode=learn", f"cpuadapt.mode={mode}"))
    subprocess.run(["mcopy", "-o", "-i", str(disk), str(cfg), "::/ETC/SERVICES.CFG"], check=True, env=env)
    cfg.unlink()


class Desktop:
    """KOs booted in QEMU on a throwaway copy of the seed disk, logged in,
    with a desktop terminal open. Also used by cpu_quota_test.py. The adaptive
    service only observes unless mode says otherwise (learn is KOs's default)."""

    def __init__(self, iso, seed, work, cpus, mode="observe"):
        self.work, self.cpus = work, cpus
        self.serial, self.qmp_path = work / "serial.log", work / "qmp.sock"
        disk = work / "disk.img"
        shutil.copyfile(seed, disk)
        if mode != "learn":
            adapt_mode(disk, mode)
        self.cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "512", "-smp", str(cpus),
                    "-boot", "d", "-cdrom", str(iso), "-drive", f"file={disk},format=raw,if=ide,snapshot=on",
                    "-display", "none", "-vga", "std", "-nic", "none", "-monitor", "none", "-machine", "usb=off",
                    "-serial", f"file:{self.serial}", "-qmp", f"unix:{self.qmp_path},server=on,wait=off"]
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.mover = None

    def __enter__(self):
        self.vm = subprocess.Popen(self.cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            wait(self.qmp_path.exists, "QMP socket", 20)
            sock = socket.socket(socket.AF_UNIX)
            sock.settimeout(10)
            sock.connect(str(self.qmp_path))
            self.stream = sock.makefile("rwb")
            json.loads(self.stream.readline())
            self.q("qmp_capabilities")
            wait(lambda: "BOOT STAGE: Complete" in self.log(), "kernel startup", 120)
            wait(lambda: "CPU telemetry: one sample a second" in self.log(), "the telemetry sampler", 30)
            for code in ("tab", *"root", "ret"):
                self.key(code)
            time.sleep(8)
            self.click(480, 789)             # the taskbar's Shell button
            time.sleep(6)
        except BaseException:
            self.__exit__(*sys.exc_info())
            raise
        return self

    def __exit__(self, kind, value, tb):
        self.stop.set()
        if self.mover:
            self.mover.join(timeout=5)
        if kind:
            print(self.log()[-5000:], file=sys.stderr)
        try:
            if kind is None:
                self.q("quit")
                self.vm.wait(timeout=20)
        finally:
            if self.vm.poll() is None:
                self.vm.send_signal(signal.SIGTERM)
                self.vm.wait(timeout=10)
        return False

    def log(self):
        return self.serial.read_text(errors="replace") if self.serial.exists() else ""

    def q(self, name, **a):
        with self.lock:
            self.stream.write(json.dumps({"execute": name, "arguments": a}).encode() + b"\n")
            self.stream.flush()
            while True:
                reply = json.loads(self.stream.readline())
                if "error" in reply:
                    raise RuntimeError(reply["error"])
                if "return" in reply:
                    return reply["return"]

    def key(self, code):
        self.q("send-key", keys=[{"type": "qcode", "data": code}], **{"hold-time": 45})
        time.sleep(0.16)

    def move(self, x, y):
        self.q("input-send-event", events=[{"type": "abs", "data": {"axis": "x", "value": x * 32767 // (W - 1)}},
                                           {"type": "abs", "data": {"axis": "y", "value": y * 32767 // (H - 1)}}])

    def click(self, x, y):
        self.move(x, y)
        time.sleep(0.15)
        for down in (True, False):
            self.q("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": "left"}}])
            time.sleep(0.15)

    def char(self, ch):
        """Types one character on KOs's keyboard layout (tools/kos_keys.py)"""
        self.q("send-key", keys=kos_keys.events(ch), **{"hold-time": 45})
        time.sleep(0.16)

    def typ(self, text):
        for ch in text:
            self.char(ch)
        self.key("ret")

    def start_mouse(self):
        """Mouse motion at a fixed rate in the free desktop area, until exit:
        input the desktop must handle all along"""
        def mover():
            i = 0
            while not self.stop.is_set():
                self.move(760 + (i % 40) * 8, 200 + (i % 25) * 6)
                i += 1
                self.stop.wait(1 / MOVES_PER_S)
        self.mover = threading.Thread(target=mover, daemon=True)
        self.mover.start()

    def command(self, text, pattern, settle=2.0):
        """Types a command and returns its new serial line matching `pattern`.
        Under load the terminal may still be drawing the last output: wait
        `settle` seconds first, and type it again if it never ran."""
        for _ in range(3):
            before = len(serial_matches(pattern, self.log()))
            time.sleep(settle)
            self.typ(text)
            try:
                return wait(lambda: (m := serial_matches(pattern, self.log()))[before:] and m[before], text, 20)
            except RuntimeError:
                self.key("ret")
                settle = 2.0
        raise RuntimeError(f"no output from {text!r}")

    def stat_lines(self):
        return [l[len("cpustat: "):] for l in completed_serial(self.log()).splitlines() if l.startswith("cpustat: ")]

    def samples(self, n, after):
        """Waits `after` seconds, then returns the last n cpustat samples"""
        before = len(self.stat_lines())
        time.sleep(after)
        self.typ(f"cpustat {n}")
        lines = wait(lambda: self.stat_lines() if len(self.stat_lines()) >= before + n else None,
                     f"cpustat {n}", 30)
        return parse(lines[before:before + n])


def run(iso, seed, work, cpus):
    with Desktop(iso, seed, work, cpus) as d:
        d.start_mouse()
        rest = d.samples(6, 8)
        d.command(f"cpuload {cpus} 25", r"cpuload: .*")
        load = d.samples(6, 9)
        model = d.command("cpumodel test", r"cpumodel: test .*")
        status = d.command("cpumodel", r"cpumodel: 6-8-5.*")
    return rest, load, model, status


def check(rest, load, cpus, model=None, status=None):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    for name, group in (("rest", rest), ("load", load)):
        seqs = [s["seq"] for s in group]
        expect(seqs == list(range(seqs[0], seqs[0] + len(seqs))), f"{name}: samples not consecutive: {seqs}")
        complete = [s for s in group if s["complete"] == 1]
        # A late wake-up of the sampler (TCG, a busy host) makes a long
        # window and a short one, both honestly marked incomplete
        expect(len(complete) * 3 >= len(group) * 2, f"{name}: {len(group) - len(complete)} incomplete windows")
        for s in group:
            tag = f"{name} seq {s['seq']}"
            expect(s["cpus"] == cpus, f"{tag}: {s['cpus']} CPUs, expected {cpus}")
            expect(s["quota"] == 100.0, f"{tag}: background quota {s['quota']}%, the control is off (#78)")
            expect(0 < s["ram_free_kib"] <= s["ram_total_kib"], f"{tag}: RAM {s['ram_free_kib']}/{s['ram_total_kib']} KiB")
            expect(s["cost_us"] < 2000, f"{tag}: sampler took {s['cost_us']} us")
            if s["complete"]:
                expect(900000 <= s["window_us"] <= 1100000, f"{tag}: window {s['window_us']} us")
                expect(abs(s["ticks"] - cpus * 100 * s["window_us"] / 1e6) <= cpus * 20,
                       f"{tag}: {s['ticks']} ticks in {s['window_us']} us on {cpus} CPUs")
            if s["input"]:
                expect(s["p50_us"] <= s["p95_us"] <= s["max_us"], f"{tag}: p50 {s['p50_us']} p95 {s['p95_us']} max {s['max_us']}")
                expect(s["max_us"] < 2000000, f"{tag}: an input waited {s['max_us']} us")
            else:
                expect(s["p95_us"] is None, f"{tag}: latency without input")
    for s in rest:
        expect(s["bg_ticks"] == 0 and s["bg_units"] == 0, f"rest seq {s['seq']}: background work at rest")
    for s in load:
        if s["complete"]:
            expect(s["cpu_pct"] >= 90, f"load seq {s['seq']}: CPU only {s['cpu_pct']}%")
            # The desktop runs at the same priority: with 1 CPU the load gets
            # about half of it, so only ask for a clear share
            expect(s["bg_pct"] >= 25 and s["bg_units"] > 0, f"load seq {s['seq']}: background {s['bg_pct']}%, {s['bg_units']} units")
    expect(statistics.median(s["cpu_pct"] for s in rest if s["cpu_pct"] is not None) < 60, "rest: CPU above 60%")
    expect(sum(s["input"] for s in rest) >= 3 * len(rest) and sum(s["input"] for s in load) >= 3 * len(load),
           "too few input events reached the desktop")
    if model is not None:
        fields = dict(kv.split("=", 1) for kv in model.split() if "=" in kv)
        reference = (Path(__file__).resolve().parent.parent /
                     "kernel/include/process/cpu_model_testdata.hpp").read_text()
        # The CLI self-check reports the default model only. The same file
        # also contains the separate deep-model vectors (not part of this count).
        default_vectors = reference.split("constexpr Vector kVectors[] = {", 1)[1].split("};", 1)[0]
        vectors = len(re.findall(r"}, [0-4] },", default_vectors))
        expect(model.endswith("PASS") and fields.get("failed") == "0", f"KOs model self-check: {model}")
        expect(int(fields.get("vectors", 0)) == vectors and fields.get("actions") == str(vectors),
               f"KOs model vectors: {model} (reference has {vectors})")
        expect(int(fields.get("max_err_e9", 10**9)) <= 100000, f"KOs model score error: {model}")   # 1e-4
        expect("no change proposed" in status, f"cpumodel proposed a change without trained weights: {status}")
    return problems


def summary(rest, load):
    def med(group, key):
        vals = [s[key] for s in group if s.get(key) is not None and s["complete"]]
        return statistics.median(vals) if vals else None
    rows = [("CPU %", "cpu_pct"), ("ready tasks", "ready"), ("input events/s", "input"),
            ("input p50 (ms)", "p50_us"), ("input p95 (ms)", "p95_us"), ("input max (ms)", "max_us"),
            ("background %", "bg_pct"), ("background units/s", "bg_units"), ("sampler cost (us)", "cost_us")]
    print("| Median of complete windows | Rest | Background load |")
    print("| --- | --- | --- |")
    for label, key in rows:
        a, b = med(rest, key), med(load, key)
        if key.endswith("_us") and key != "cost_us":
            a, b = (None if a is None else round(a / 1000, 1)), (None if b is None else round(b / 1000, 1))
        a, b = (None if a is None else round(a, 1)), (None if b is None else round(b, 1))
        print(f"| {label} | {a} | {b} |")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--cpus", type=int, default=int(os.environ.get("KOS_QEMU_CPUS", "2")))
    p.add_argument("--json", type=Path)
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-telemetry-") as d:
        rest, load, model, status = run(args.iso.resolve(), args.seed.resolve(), Path(d), args.cpus)
    summary(rest, load)
    print(model)
    if args.json:
        args.json.write_text(json.dumps({"rest": rest, "load": load}, indent=2))
    problems = check(rest, load, args.cpus, model, status)
    for line in problems:
        print("FAIL:", line)
    print(f"CPU telemetry: {'FAIL' if problems else 'PASS'} ({args.cpus} vCPU)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
