#!/usr/bin/env python3
"""The adaptive service's experiences on disk, in QEMU (#474, kernel/docs/cpu_experience.md).

Four boots on a disk that is kept between them; QEMU is killed at the end of
each, as in a power cut:

1. the store opens by itself and writes batches; on the disk the records are
   numbered 1..N without a gap, all from boot 1;
2. the next boot goes on with N+1, as boot 2;
3. with the newest record on the disk damaged, the store opens, leaves it and
   goes on; the reader counts it as invalid;
4. on a fresh disk whose /var/lib/cpuadapt is a file, the store says so and
   the service goes on taking its steps.

usage: cpu_experience_test.py ISO SEED [--cpus N] [--json FILE]
"""
import argparse
import json
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_experience as store  # noqa: E402
from cpu_telemetry_test import Desktop, wait  # noqa: E402

STATUS = r"cpuadapt: result=\S+ .*store_max_write_us=\d+"
BATCH = 32


def fields(line):
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


class Boot(Desktop):
    """The desktop of cpu_telemetry_test.py, on a disk kept between boots"""

    def __init__(self, iso, disk, work, cpus):
        self.work, self.cpus = work, cpus
        self.serial, self.qmp_path = work / "serial.log", work / "qmp.sock"
        self.cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "512", "-smp", str(cpus),
                    "-boot", "d", "-cdrom", str(iso), "-drive", f"file={disk},format=raw,if=ide",
                    "-display", "none", "-vga", "std", "-nic", "none", "-monitor", "none", "-machine", "usb=off",
                    "-serial", f"file:{self.serial}", "-qmp", f"unix:{self.qmp_path},server=on,wait=off"]
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.mover = None

    def status(self):
        return fields(self.command("cpuadapt", STATUS, 1.0))

    def cut(self):
        """Power off: whatever is still in memory is lost"""
        self.vm.send_signal(signal.SIGKILL)
        self.vm.wait(timeout=10)

    def __exit__(self, kind, value, tb):
        if self.vm.poll() is None:
            return super().__exit__(kind, value, tb)
        if kind:
            print(self.log()[-5000:], file=sys.stderr)
        return False


def until_written(b, at_least, seconds=240):
    deadline = time.time() + seconds
    while True:
        s = b.status()
        if s.get("store") == "ok" and int(s["store_written"]) >= at_least:
            return s
        if time.time() > deadline:
            raise RuntimeError(f"the store never wrote {at_least} records: {s}")
        time.sleep(10)


def boot(iso, disk, root, name, cpus, at_least=BATCH):
    work = root / name
    work.mkdir()
    with Boot(iso, disk, work, cpus) as b:
        wait(lambda: "CPU experience store: open" in b.log(), "the store opening", 60)
        s = until_written(b, at_least)
        b.cut()
    return s


def read(disk):
    records, invalid = store.read_segments(disk)
    return records, invalid, store.summary(records, invalid)


def expect(ok, what):
    if not ok:
        raise RuntimeError(what)


def damage_newest(disk, work):
    """Flips a byte in the newest record on the disk"""
    records, _, _ = read(disk)
    seg = records[-1]["segment"]
    name = f"exp{seg:02d}.bin"
    local = work / name
    subprocess.run(["mcopy", "-n", "-i", str(disk), f"::/var/lib/cpuadapt/{name}", str(local)], check=True)
    data = bytearray(local.read_bytes())
    data[len(data) - store.RECORD + 20] ^= 0x40
    local.write_bytes(bytes(data))
    subprocess.run(["mcopy", "-o", "-i", str(disk), str(local), f"::/var/lib/cpuadapt/{name}"], check=True)
    return records[-1]["number"]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("iso", type=Path)
    ap.add_argument("seed", type=Path)
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--json", type=Path)
    args = ap.parse_args()
    result = {}
    with tempfile.TemporaryDirectory(prefix="kos-experience-test-") as tmp:
        root = Path(tmp)
        disk = root / "disk.img"
        shutil.copyfile(args.seed, disk)

        # 1. The store writes by itself
        s1 = boot(args.iso, disk, root, "boot1", args.cpus)
        r1, bad1, sum1 = read(disk)
        expect(s1["store_boot"] == "1" and s1["store_errors"] == "0" and s1["store_dropped"] == "0", f"boot 1 status: {s1}")
        expect(sum1["boots"] == [1] and bad1 == 0 and sum1["unique_numbers"], f"boot 1 disk: {sum1}")
        expect([e["number"] for e in r1] == list(range(1, len(r1) + 1)), "boot 1: numbers with a gap")
        expect(len(r1) >= int(s1["store_written"]), f"boot 1: {len(r1)} on disk, {s1['store_written']} reported written")
        # KOs learns by default (#475): the rule is in charge from the first step
        expect(s1["mode"] == "learn", f"boot 1 mode: {s1}")
        expect(sum1["complete_outcomes"] >= len(r1) - 1 and sum1["charge"]["rule"] == len(r1),
               f"boot 1 outcomes: {sum1}")
        expect(all(e["cpus"] == args.cpus and e["ram_total_kib"] > 0 for e in r1), "boot 1: implausible inputs")
        result["boot1"] = {"status": s1, "disk": sum1}

        # 2. The next boot goes on where it stopped
        s2 = boot(args.iso, disk, root, "boot2", args.cpus)
        r2, bad2, sum2 = read(disk)
        expect(s2["store_boot"] == "2", f"boot 2 status: {s2}")
        expect(sum2["boots"] == [1, 2] and bad2 == 0 and sum2["unique_numbers"], f"boot 2 disk: {sum2}")
        second = [e for e in r2 if e["boot"] == 2]
        expect(second[0]["number"] == r1[-1]["number"] + 1, "boot 2 does not go on from boot 1's last record")
        expect([e["number"] for e in r2] == list(range(1, len(r2) + 1)), "boot 2: numbers with a gap")
        result["boot2"] = {"status": s2, "disk": sum2}

        # 3. A damaged record is left out, and the store goes on
        damaged = damage_newest(disk, root)
        s3 = boot(args.iso, disk, root, "boot3", args.cpus)
        r3, bad3, sum3 = read(disk)
        expect(s3["store_boot"] == "3" and s3["store_errors"] == "0", f"boot 3 status: {s3}")
        expect(bad3 == 1 and sum3["unique_numbers"] and 3 in sum3["boots"], f"boot 3 disk: {sum3}")
        third = [e for e in r3 if e["boot"] == 3]
        expect(third[0]["number"] == damaged, "boot 3 does not go on after the last valid record")
        result["boot3"] = {"status": s3, "disk": sum3}

        # 4. No directory: the service goes on without the store
        fresh = root / "fresh.img"
        shutil.copyfile(args.seed, fresh)
        blocker = root / "cpuadapt"
        blocker.write_text("not a directory\n")
        for folder in ("::/var", "::/var/lib"):
            if subprocess.run(["mdir", "-i", str(fresh), folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(fresh), folder], check=True)
        subprocess.run(["mcopy", "-i", str(fresh), str(blocker), "::/var/lib/cpuadapt"], check=True)
        work = root / "boot4"
        work.mkdir()
        with Boot(args.iso, fresh, work, args.cpus) as b:
            wait(lambda: "CPU experience store: no directory" in b.log(), "the store refusing", 90)
            first = b.status()
            time.sleep(20)
            later = b.status()
            b.cut()
        expect(first["store"] == "no-dir" and later["running"] == "1", f"boot 4 status: {later}")
        expect(int(later["steps"]) > int(first["steps"]), "boot 4: the service stopped taking steps")
        result["boot4"] = {"first": first, "later": later}

    for k in ("boot1", "boot2", "boot3"):
        s = result[k]["status"]
        print(f"{k}: written={s['store_written']} boot={s['store_boot']} max_write_us={s['store_max_write_us']} "
              f"mean_cost_us={s['mean_cost_us']} disk={result[k]['disk']['records']} records")
    print("cpu experience store: PASS (written, resumed, damaged record left, no directory)")
    if args.json:
        args.json.write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
