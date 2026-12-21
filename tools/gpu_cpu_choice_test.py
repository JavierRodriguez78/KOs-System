#!/usr/bin/env python3
"""GPU or CPU for the adaptive service's model file (#278,
kernel/docs/cpu_adaptive.md#gpu-or-cpu).

Each profile boots KOs in QEMU (GRUB's LEGACY entry: cube3d reaches the 3D
device only from there) with two model files on its disk:

  s24.mdl  6-24-5, 293 parameters: cheaper on the CPU than the GPU's cost
  big.mdl  6-256-256-5, 68,869: too slow for the CPU's budget

and checks, with `cpuadapt` in a terminal:

  - the service still only observes, and `cpuadapt active model` is refused;
  - s24 runs on the CPU (`small`, or the GPU's reason without one);
  - big runs on the GPU once it has been free for 5 windows, keeps no copy in
    RAM, and is not run at all without a GPU;
  - `cpuadapt run cpu|gpu` force a side, without a silent change;
  - with cube3d drawing for 30 s: where the model ran in each window, and
    that it is back on the GPU after;
  - `cpuadapt fault gpu`: the device lost midway through an inference. Big is
    then not run (the rule decides), the GPU is never used again, and KOs
    goes on: s24 loads again and runs on the CPU.

  none   no virtio-gpu
  soft   VirGL on llvmpipe; cube3d's frames are copied back
  gpu    VirGL on the host's GPU (WSL: D3D12), the same

usage: gpu_cpu_choice_test.py ISO SEED [--profiles none,soft,gpu] [--json FILE] [--busy]
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_file as mf  # noqa: E402
import gpu_async_latency as A  # noqa: E402
import gpu_profile as P  # noqa: E402
from cpu_model_collect import wait_until_quiet  # noqa: E402
from cpu_telemetry_test import wait  # noqa: E402

PROFILES = {"none": ("cpu", None), "soft": ("soft-copy", "llvmpipe"), "gpu": ("gpu-copy", "gpu")}
MEAN, SCALE = [50.0, 1.0, 100.0, 50.0, 30.0, 50.0], [30.0, 1.5, 100.0, 30.0, 30.0, 30.0]
MODELS = {"s24.mdl": (24,), "big.mdl": (256, 256)}
CUBE_S = 30
KEYS = {" ": "spc", "-": "minus", "/": "kp_divide", ".": "dot"}     # Spanish layout: `slash` is '-'
STATUS = r"cpuadapt: result=\w+ .*"
RECORD = re.compile(r"cpuadapt-log: seq=(\d+) .*? frames=(\d+) .*? model=(\S+) .*? run=(\S+) place=(\S+) "
                    r"gpu_wait_us=(\d+) gpu_busy_pct=([\d.]+)")


class Guest(A.Guest):
    def typ(self, text):
        for ch in text:
            self.key(KEYS.get(ch, ch))
        self.key("ret")

    def status(self, command="cpuadapt"):
        """Its fields. Another message may cut the serial line: then ask again
        (every command used here can be repeated)"""
        for _ in range(5):
            line = self.command(command, STATUS)
            s = dict(kv.split("=", 1) for kv in line.split()[1:] if "=" in kv)
            if all(k in s for k in ("result", "mode", "where", "place", "gpu", "gpu_retries")):
                return s
        raise RuntimeError(f"no whole status line: {line!r}")

    def until(self, check, what, seconds):
        """The status once check(status) holds"""
        deadline = time.monotonic() + seconds
        while True:
            s = self.status()
            if check(s):
                return s
            if time.monotonic() > deadline:
                raise RuntimeError(f"{what}: {s}")
            time.sleep(2)

    def records(self, n=64):
        before = len(self.log())
        self.command(f"cpuadapt log {n}", r"cpuadapt-log: .*")
        time.sleep(3)
        return [{"seq": int(m[1]), "frames": int(m[2]), "model": m[3], "run": m[4], "place": m[5],
                 "wait_us": int(m[6]), "busy_pct": float(m[7])}
                for m in (RECORD.search(line) for line in self.log()[before:].splitlines()) if m]


def disk(seed, work):
    out = work / "seed.img"
    out.write_bytes(seed.read_bytes())
    for name, hidden in MODELS.items():
        (work / name).write_bytes(mf.pack(mf.random_layers((6, *hidden, 5), 278), MEAN, SCALE))
    subprocess.run(["mcopy", "-i", str(out), *(str(work / n) for n in MODELS), "::/"], check=True,
                   env=dict(os.environ, MTOOLS_NO_VFAT="1"))
    return out


def run(name, iso, seed, cpus, gpu_env, quiet):
    profile, gl = PROFILES[name]
    if quiet:
        wait_until_quiet()
    saved = dict(os.environ)
    os.environ.pop("GALLIUM_DRIVER", None)
    if gl:
        os.environ.update(gpu_env if gl == "gpu" else {"GALLIUM_DRIVER": gl})
    r = {"profile": name}
    try:
        with tempfile.TemporaryDirectory(prefix="kos-choice-") as d:
            work = Path(d)
            image = disk(seed, work)
            (work / "vm").mkdir()
            with Guest(iso, image, work / "vm", cpus, P.PROFILES[profile][0]) as g:
                wait(lambda: re.search(r"virtio-gpu(\.models|: models not run on the device)", g.log()), "the boot check", 120)
                r["boot"] = g.status()
                r["active_model"] = g.status("cpuadapt active model")
                g.command("cpuadapt model file /s24.mdl", STATUS)
                r["s24"] = g.until(lambda s: s["file_status"] == "ok" and s["gpu"] != "loading" and int(s["on_cpu"]) +
                                   int(s["on_gpu"]) >= 3, "s24", 90)
                g.command("cpuadapt model file /big.mdl", STATUS)
                r["big"] = g.until(lambda s: s["file_status"] not in ("loading", "no-model") and s["gpu"] != "loading" and
                                   int(s["on_gpu"]) + int(s["not_run"]) + int(s["on_cpu"]) >= 8, "big", 120)
                if r["big"]["where"] == "gpu":
                    r["big_records"] = g.records(8)
                g.command("cpuadapt run cpu", STATUS)
                r["forced_cpu"] = g.until(lambda s: s["place"] in ("forced", "cpu-too-slow"), "run cpu", 30)
                g.command("cpuadapt run gpu", STATUS)
                r["forced_gpu"] = g.until(lambda s: s["place"] == "forced" or s["where"] == "none" and s["place"] != "cpu-too-slow",
                                          "run gpu", 30)
                g.command("cpuadapt run auto", STATUS)
                if gl:
                    g.until(lambda s: s["where"] == "gpu", "back on the GPU", 60)
                    g.typ(f"cube3d 320 240 --hardware --bench {CUBE_S}")
                    time.sleep(CUBE_S + 20)
                    r["cube_records"] = g.records(64)
                    r["after_cube"] = g.until(lambda s: s["where"] == "gpu", "on the GPU after cube3d", 60)
                    g.command("cpuadapt fault gpu", STATUS)
                    r["lost"] = g.until(lambda s: s["gpu"] == "lost", "the device lost", 60)
                    r["lost_log"] = [line for line in g.log().splitlines() if "gave no scores" in line or "lost midway" in line]
                    g.command("cpuadapt model file /s24.mdl", STATUS)
                    r["after_lost"] = g.until(lambda s: s["file_status"] == "ok" and s["gpu"] != "loading" and
                                              int(s["on_cpu"]) + int(s["not_run"]) >= 3, "s24 after the loss", 90)
                r["final"] = g.status()
                r["service_log"] = [line for line in g.log().splitlines() if line.startswith("CPU adaptive service")]
                libs, _ = P.host_view(g.vm.pid)
                r["gpu_driver_loaded"] = sorted(lib for lib in libs if P.GPU_LIBS.search(lib))
                r["renderer"] = (re.search(r'virtio-gpu\.host-renderer: "([^"]*)"', g.log()) or [None, None])[1]
    finally:
        os.environ.clear()
        os.environ.update(saved)
    return r


def windows(records):
    """The records of cube3d's windows, and of those after it"""
    on = [x for x in records if x["frames"]]
    after = [x for x in records if on and x["seq"] > on[-1]["seq"]]
    return on, after


def check(r):
    name = r["profile"]
    gl = PROFILES[name][1]
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    expect(r["boot"]["mode"] == "observe" and r["boot"]["on"] == "1", f"not observing at boot: {r['boot']}")
    expect(r["active_model"]["result"] == "refused", "cpuadapt active model was not refused")
    s24, big = r["s24"], r["big"]
    expect(s24["where"] == "cpu" and s24["cpu_ok"] == "1" and int(s24["model_ram_kib"]) > 0, f"s24: {s24}")
    expect(int(big["cpu_infer_us"]) > 1000 and big["cpu_ok"] == "0" and big["model_ram_kib"] == "0", f"big on the CPU: {big}")
    expect(r["forced_cpu"]["where"] == "none" and r["forced_cpu"]["place"] == "cpu-too-slow", f"run cpu: {r['forced_cpu']}")
    expect(r["final"]["mode"] == "observe", "the service took charge")
    if not gl:
        expect(s24["place"] == "gpu-no-device" and s24["gpu"] == "no-device", f"s24 without a GPU: {s24}")
        expect(big["where"] == "none" and big["place"] == "gpu-no-device" and big["model_gpu_kib"] == "0", f"big without a GPU: {big}")
        expect(r["forced_gpu"]["where"] == "none" and r["forced_gpu"]["place"] == "gpu-no-device", f"run gpu: {r['forced_gpu']}")
        return problems
    expect(s24["place"] == "small" and s24["worth"] == "0", f"s24 with a GPU: {s24}")
    expect(big["where"] == "gpu" and big["place"] == "gpu-free" and int(big["model_gpu_kib"]) > 200 and
           big["changes"] == "1" and big["to_gpu"] == "1", f"big: {big}")
    expect(all(x["run"] == "gpu" and x["model"] != "-" for x in r.get("big_records", [])[-3:]), "big's records on the GPU")
    expect(r["forced_gpu"]["where"] == "gpu" and r["forced_gpu"]["place"] == "forced", f"run gpu: {r['forced_gpu']}")
    on, after = windows(r["cube_records"])
    expect(len(on) >= CUBE_S // 2, f"cube3d drew in {len(on)} windows")
    # The rule: off the GPU after 2 busy windows in a row, and back after 5 free ones
    busy = [x["busy_pct"] >= 25.0 for x in on]
    if any(a and b for a, b in zip(busy, busy[1:])):
        expect(sum(x["run"] == "none" for x in on) >= len(on) // 2, "busy, yet it stayed on the GPU")
    expect(int(r["after_cube"]["changes"]) - int(big["changes"]) <= 6, "it switched to and fro")
    lost = r["lost"]
    expect(lost["where"] == "none" and lost["place"] == "gpu-lost" and lost["model_gpu_kib"] == "0" and
           lost["gpu_failures"] == "1", f"lost: {lost}")
    expect(any("the device was lost" in line for line in r["lost_log"]), f"not lost midway: {r['lost_log']}")
    after_lost = r["after_lost"]
    expect(after_lost["where"] == "cpu" and after_lost["gpu"] == "lost" and after_lost["on_gpu"] == "0", f"after the loss: {after_lost}")
    expect(bool(r["gpu_driver_loaded"]) == (gl == "gpu"), f"not computed where asked: {r['renderer']}")
    return problems


def report(r):
    print(f"\n{r['profile']}: {r.get('renderer')}; GPU driver in QEMU {r['gpu_driver_loaded'] or 'none'}")
    for key in ("s24", "big", "forced_cpu", "forced_gpu", "after_cube", "lost", "after_lost"):
        s = r.get(key)
        if s:
            print(f"  {key:10} where={s['where']} place={s['place']} gpu={s['gpu']} cpu_us={s['cpu_infer_us']} "
                  f"gpu_cpu_us={s['gpu_cpu_us']} gpu_wait_us={s['gpu_wait_us']} ram_kib={s['model_ram_kib']} "
                  f"gpu_kib={s['model_gpu_kib']} changes={s['changes']} failures={s['gpu_failures']}")
    if r.get("cube_records"):
        on, after = windows(r["cube_records"])
        runs = lambda xs: {k: sum(x["run"] == k for x in xs) for k in ("gpu", "cpu", "none")}  # noqa: E731
        busy = sorted(x["busy_pct"] for x in on)
        print(f"  cube3d: {len(on)} windows, model {runs(on)}, KOs's 3D work median {busy[len(busy) // 2] if busy else '-'}%; "
              f"after: {len(after)} windows, {runs(after)}")
        print("  " + " ".join(f"{x['run'][0]}{'*' if x['frames'] else ''}" for x in r["cube_records"]))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--profiles", default="none,soft,gpu")
    p.add_argument("--cpus", type=int, default=2)
    p.add_argument("--json", type=Path)
    p.add_argument("--busy", action="store_true", help="do not wait for the computer to be quiet: the checks hold, the times do not")
    args = p.parse_args()
    gpu_env = {"GALLIUM_DRIVER": "d3d12", "LD_LIBRARY_PATH": P.WSL_LIB} if os.path.isdir(P.WSL_LIB) else {}
    out, failed = [], False
    for name in args.profiles.split(","):
        r = run(name, args.iso.resolve(), args.seed.resolve(), args.cpus, gpu_env, not args.busy)
        out.append(r)
        problems = check(r)
        failed |= bool(problems)
        report(r)
        for line in problems:
            print("FAIL:", line)
        print(f"{name}: {'FAIL' if problems else 'PASS'}", flush=True)
    if args.json:
        args.json.write_text(json.dumps(out, indent=2))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
