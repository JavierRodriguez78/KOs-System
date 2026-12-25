#!/usr/bin/env python3
"""The input latency and cube3d's frame time with inferences on the virtual
GPU and without them (#276, kernel/docs/gpu_compute.md).

With cube3d drawing on the device and the mouse moving, KOs computes a 96 MiB
model four times a second in alternate blocks of 10 s. The second boot has the
opposite order. `gpucompute posted` runs first: the results, deadlines and
cancellations. One value per block: the median of its one second windows.
Nothing else should use the computer.

  scanout   the device draws the desktop too, and shows cube3d without a copy
  copy      the desktop is the CPU's; each frame of cube3d is read back
  soft-, gpu-   on llvmpipe, on the host's GPU

usage: gpu_async_latency.py ISO SEED [--profiles gpu-scanout,...] [--json FILE]
       [--check]   functional: one boot each, no limits on times
"""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_collect as C  # noqa: E402
import gpu_profile as P  # noqa: E402
from cpu_telemetry_test import parse, wait  # noqa: E402

PROFILES = {name: P.PROFILES[name] for name in ("soft-scanout", "soft-copy", "gpu-scanout", "gpu-copy")}
BLOCKS = 8
SKIP = 2                    # windows at the start of a block that may belong to the one before
# Set before measuring
INPUT_MS, FRAME = 5.0, 1.25     # the p95 of the input may grow this much; the frame time, this many times


class Guest(C.Desktop):
    def __init__(self, iso, seed, work, cpus, devices):
        super().__init__(iso, seed, work, cpus)
        at = self.cmd.index("-vga")
        self.cmd[at:at + 2] = devices
        self.cmd[self.cmd.index("-display") + 1] = "egl-headless"

    def q(self, name, **a):
        reply = super().q(name, **a)
        if name == "qmp_capabilities":      # GRUB: the LEGACY graphics entry, as in gpu_profile.py.
            time.sleep(2.5)                 # Deliberately use the large legacy research workload.
            for code in ("down", "down", "down", "ret"):
                self.key(code)
        return reply


def blocks_of(log):
    """The samples of each block, and the block's own line"""
    out, now = [], None
    for line in log.splitlines():
        m = re.search(r"gpucompute: block=(\d+) on=(\d) (begins|ends)(.*)", line)
        if m and m[3] == "begins":
            now = {"block": int(m[1]), "on": m[2] == "1", "samples": []}
        elif m and now:
            now |= {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", m[4])}
            out.append(now)
            now = None
        elif now and line.startswith("cpustat: "):
            try:
                now["samples"] += [s for s in parse([line[9:]]) if "cost_us" in s]
            except ValueError:
                pass                    # another message in the middle of it
    for b in out:
        good = [s for s in b.pop("samples")[SKIP:] if s["complete"]]
        inputs = [s["p95_us"] / 1000 for s in good if s["p95_us"] is not None]
        frames = [s["frame_us"] / 1000 for s in good if s["frames"]]
        b |= {"windows": len(good), "input_ms": statistics.median(inputs) if inputs else None,
              "frame_ms": statistics.median(frames) if frames else None}
    return out


def boot(name, order, iso, seed, cpus, gpu_env, quiet):
    devices, _, on_gpu = PROFILES[name]
    saved = dict(os.environ)
    os.environ.pop("GALLIUM_DRIVER", None)
    os.environ.update(gpu_env if on_gpu else {"GALLIUM_DRIVER": "llvmpipe"})
    try:
        with tempfile.TemporaryDirectory(prefix="kos-async-") as work, Guest(iso, seed, Path(work), cpus, devices) as d:
            if "Execution mode: LEGACY" not in d.log():
                raise RuntimeError("legacy GPU laboratory boot not confirmed")
            d.typ("gpucompute posted")
            wait(lambda: "gpucompute: posted done " in d.log(), "gpucompute posted", 300)
            posted = [l for l in d.log().splitlines() if l.startswith("gpucompute: posted ")]
            d.start_mouse()
            d.command("cpustat record 400", r"cpustat-stream: .*")
            d.command(f"gpucompute latency {order}", r"gpucompute: host=.*")      # again if keys were lost
            wait(lambda: "gpucompute: latency loaded" in d.log(), "the model", 120)
            d.typ("cube3d 320 240 --hardware")
            wait(lambda: "gpucompute: block=0" in d.log(), "cube3d's frames", 130)
            host = C.HostLoad(d.vm.pid)
            wait(lambda: "gpucompute: latency done" in d.log(), "the blocks", 200)
            others = host.read()
            log = d.log()
            libs, _ = P.host_view(d.vm.pid)
    finally:
        os.environ.clear()
        os.environ.update(saved)
    if quiet and others > C.HostLoad.MAX_CORES:
        raise C.Busy
    renderer = re.search(r'virtio-gpu\.host-renderer: "([^"]*)"', log)
    return {"profile": name, "order": order, "renderer": renderer[1] if renderer else None, "posted": posted,
            "gpu_driver_loaded": any(P.GPU_LIBS.search(l) for l in libs), "others_cores": round(others, 2), "blocks": blocks_of(log),
            "end": re.search(r"gpucompute: latency done.*", log)[0], "on_device": "shows its frames without a copy" in log}


def check(name, boots, times):
    problems = []
    for b in boots:
        if not any("posted done right=2 of=2" in l for l in b["posted"]):
            problems.append(f"posted work: {b['posted']}")
        if 'result="ok"' not in b["end"] or len(b["blocks"]) != BLOCKS:
            problems.append(f"{len(b['blocks'])} blocks, {b['end']}")
        for x in b["blocks"]:
            if x["wrong"] or (x["inferences"] == 0) == x["on"]:
                problems.append(f"inferences: {x}")
            if x["input_ms"] is None or x["frame_ms"] is None:
                problems.append(f"no input or frames measured: {x}")
        if b["gpu_driver_loaded"] != PROFILES[name][2] or b["on_device"] != name.endswith("scanout"):
            problems.append(f"not drawn where asked: {b['renderer']}, shown without a copy: {b['on_device']}")
    if problems:
        return problems, None
    of = lambda key, on: statistics.median(x[key] for b in boots for x in b["blocks"] if x["on"] == on)  # noqa: E731
    r = {k: (of(k, False), of(k, True)) for k in ("input_ms", "frame_ms", "lock_max_us")}
    if times and r["input_ms"][1] > r["input_ms"][0] + INPUT_MS:
        problems.append(f"the input's p95 grew more than {INPUT_MS} ms")
    if times and r["frame_ms"][1] > r["frame_ms"][0] * FRAME:
        problems.append(f"frames take more than {FRAME} times as long")
    return problems, r


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--profiles", default=",".join(PROFILES))
    p.add_argument("--cpus", type=int, default=2)
    p.add_argument("--json", type=Path)
    p.add_argument("--check", action="store_true")
    args = p.parse_args()
    gpu_env = {"GALLIUM_DRIVER": "d3d12", "LD_LIBRARY_PATH": P.WSL_LIB} if os.path.isdir(P.WSL_LIB) else {}
    out, failed = {}, False
    for name in args.profiles.split(","):
        boots = []
        for order in (0,) if args.check else (0, 1):
            for attempt in range(3):
                if not args.check:
                    C.wait_until_quiet()
                try:
                    boots.append(boot(name, order, args.iso.resolve(), args.seed.resolve(), args.cpus, gpu_env, not args.check))
                    break
                except C.Busy:
                    print(f"{name}: other work used the computer, again", flush=True)
            else:
                sys.exit("no quiet run in 3 attempts")
        out[name] = boots
        problems, r = check(name, boots, not args.check)
        failed |= bool(problems)
        print(f"\n{name}: {boots[0]['renderer']}")
        for b in boots:
            print("\n".join("  " + l for l in b["posted"]))
            for x in b["blocks"]:
                print("  " + " ".join(f"{k}={v}" for k, v in x.items()))
        if r:
            print("  without, with inferences: " + "; ".join(f"{k} {a:.1f}, {b:.1f}" for k, (a, b) in r.items()))
        for line in problems:
            print("FAIL:", line)
        print(f"{name}: {'FAIL' if problems else 'PASS'}", flush=True)
    if args.json:
        args.json.write_text(json.dumps(out, indent=2))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
