#!/usr/bin/env python3
"""Matrix products on the virtual GPU and on the CPU, in KOs under QEMU
(#273, #275, kernel/docs/gpu_compute.md).

Each profile boots KOs, runs `gpucompute` and `gpucompute memory` in a
terminal and reads their lines from the serial log. The host side checks separately who computed, as
gpu_profile.py does: the GL driver QEMU loaded and the card's load. Profiles
run one at a time: nothing else should use the computer.

  soft, gpu          TCG: VirGL on llvmpipe, and on the host's GPU
  soft-kvm, gpu-kvm  the same with KVM, where KOs's CPU runs at full speed
                     (not by default: they need access to /dev/kvm)
  none               no virtio-gpu: gpucompute must say so

usage: gpu_compute_profile.py ISO SEED [--profiles soft,gpu,...] [--json FILE]
"""
import argparse
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gpu_profile as P  # noqa: E402
from cpu_model_collect import wait_until_quiet  # noqa: E402
from cpu_telemetry_test import Desktop, wait  # noqa: E402

PROFILES = {"soft": ("tcg", "llvmpipe"), "gpu": ("tcg", "gpu"), "soft-kvm": ("kvm", "llvmpipe"),
            "gpu-kvm": ("kvm", "gpu"), "none": ("tcg", None)}
SIZES = 7
# Set before measuring, in KiB. RAM a loaded model may take: the 256 KiB stage
# and control data, with room for what the desktop allocates meanwhile
RAM_LOADED, RAM_LEFT = 1024, 256
CARD_PART = 0.8             # of the model: what the card must lose on loading, and get back
MEMORY_LINES = 4            # 24 MiB, its refusal and reloads, 96 MiB


class Guest(Desktop):
    def __init__(self, iso, seed, work, cpus, accel, gl):
        super().__init__(iso, seed, work, cpus)
        self.cmd[self.cmd.index("-accel") + 1] = accel
        if gl:
            self.cmd[self.cmd.index("-display") + 1] = "egl-headless"
            self.cmd += ["-device", "virtio-gpu-gl-pci"]

    def q(self, name, **a):
        reply=super().q(name, **a)
        if name=="qmp_capabilities":
            # The original large stress profiles deliberately use the
            # explicit LEGACY graphical entry, never the protected default.
            time.sleep(2.5)
            for code in ("down","down","down","ret"):
                self.key(code)
        return reply


def run(name, iso, seed, cpus, gpu_env):
    accel, gl = PROFILES[name]
    wait_until_quiet()
    saved = dict(os.environ)
    os.environ.pop("GALLIUM_DRIVER", None)
    if gl:
        os.environ.update(gpu_env if gl == "gpu" else {"GALLIUM_DRIVER": gl})
    card = P.Telemetry()
    try:
        with tempfile.TemporaryDirectory(prefix="kos-compute-") as work, Guest(iso, seed, Path(work), cpus, accel, gl) as d:
            card.start()
            if "Execution mode: LEGACY" not in d.log():
                raise RuntimeError("legacy GPU laboratory boot not confirmed")
            time.sleep(3)
            began = time.monotonic()
            d.typ("gpucompute")
            wait(lambda: "gpucompute: done " in d.log(), "gpucompute", 300)
            ended = time.monotonic()
            if gl:
                d.typ("gpucompute memory")
                wait(lambda: "gpucompute: memory done " in d.log(), "gpucompute memory", 900)
            libs, _ = P.host_view(d.vm.pid)
            log = d.log()
    finally:
        card.finish()
        os.environ.clear()
        os.environ.update(saved)
    rows = [{k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", line)} | {"ok": line.rstrip().endswith(" ok")}
            for line in log.splitlines() if line.startswith("gpucompute: side=")]
    host = re.search(r'gpucompute: host="([^"]*)" float_textures=(\d) compute_shaders=(\d)', log)
    done = re.search(r"gpucompute: done right=(\d+) of=(\d+) resources_left=(\d+)", log)
    memory = [{k: int(v) for k, v in re.findall(r"(\w+)=(-?\d+)\b", line)} |
              {"kind": line.split()[1], "result": re.search(r'result="([^"]*)"', line)[1], "ok": line.rstrip().endswith(" ok")}
              for line in log.splitlines() if re.match(r"gpucompute: (memory side|refusal|reload) ?", line)]
    load = [s[1] for s in card.window(began, ended)]
    return {"profile": name, "accel": accel, "renderer": host[1], "float_textures": host[2] == "1",
            "compute_shaders": host[3] == "1", "rows": rows, "right": int(done[1]), "of": int(done[2]),
            "resources_left": int(done[3]), "said_no": "the CPU computes" in log,
            "gpu_driver_loaded": sorted(l for l in libs if P.GPU_LIBS.search(l)), "gpu_load_max": max(load, default=None),
            "memory": memory, "card_mib": [(round(s[0] - ended, 1), s[2]) for s in card.samples if s[0] >= ended]}


def check(r):
    _, gl = PROFILES[r["profile"]]
    if not gl:
        return [] if r["said_no"] and r["of"] == 0 else [f"expected no 3D device: {r}"]
    problems = []
    if (r["right"], r["of"]) != (SIZES, SIZES) or len(r["rows"]) != SIZES or not all(x["ok"] for x in r["rows"]):
        problems.append(f"{r['right']} right of {r['of']}: {r['rows']}")
    if r["resources_left"]:
        problems.append(f"{r['resources_left']} resources left on the device")
    software = any(s in r["renderer"].lower() for s in P.SOFTWARE)
    if software != (gl == "llvmpipe") or bool(r["gpu_driver_loaded"]) != (gl == "gpu"):
        problems.append(f"not computed where asked: {r['renderer']}, {r['gpu_driver_loaded']}")
    if len(r["memory"]) != MEMORY_LINES:
        problems.append(f"{len(r['memory'])} memory lines of {MEMORY_LINES}")
    for m in r["memory"]:
        if not m["ok"]:
            problems.append(f"wrong: {m}")
        if m["kind"] == "memory":
            model = m["model_kib"]
            if max(m["ram_loaded_kib"], m["ram_peak_kib"]) > RAM_LOADED or abs(m["ram_after_kib"]) > RAM_LEFT:
                problems.append(f"RAM taken by a model of {model} KiB: {m}")
            if gl == "gpu" and (m["card_loaded_kib"] < CARD_PART * model or m["card_after_kib"] > (1 - CARD_PART) * model):
                problems.append(f"the card's memory does not follow the model: {m}")
        if m["kind"] == "reload" and (abs(m["ram_kib"]) > RAM_LEFT or (gl == "gpu" and m["card_kib"] > (1 - CARD_PART) * 24576)):
            problems.append(f"memory lost by loading again: {m}")
    return problems


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--profiles", default="none,soft,gpu")
    p.add_argument("--cpus", type=int, default=2)
    p.add_argument("--json", type=Path)
    args = p.parse_args()
    gpu_env = {"GALLIUM_DRIVER": "d3d12", "LD_LIBRARY_PATH": P.WSL_LIB} if os.path.isdir(P.WSL_LIB) else {}
    out, failed = [], False
    for name in args.profiles.split(","):
        r = run(name, args.iso.resolve(), args.seed.resolve(), args.cpus, gpu_env)
        out.append(r)
        problems = check(r)
        failed |= bool(problems)
        print(f"\n{name} ({r['accel']}): {r['renderer']}; compute shaders {r['compute_shaders']}; "
              f"GPU driver in QEMU {r['gpu_driver_loaded'] or 'none'}; card load up to {r['gpu_load_max']}%")
        if r["rows"]:
            print("| Parameters | Upload | First | GPU: whole | send | wait | read | CPU | Error |\n|" + "---|" * 9)
        for x in r["rows"]:
            if not x["ok"]:
                continue
            ms = [f"{x[k] / 1000:.2f}" for k in ("upload_us", "first_us", "gpu_us", "send_us", "wait_us", "read_us", "cpu_us")]
            print(f"| {x['params']:,} | " + " | ".join(ms) + f" | {x['error_e9'] / 1e9:.1e} |")
        for m in r["memory"]:
            print("  " + " ".join(f"{k}={v}" for k, v in m.items()))
        if r["memory"] and r["card_mib"]:
            used = [v for _, v in r["card_mib"]]
            print(f"  nvidia-smi, the whole card: {used[0]:.0f} MiB at the start, {min(used):.0f} to {max(used):.0f}, {used[-1]:.0f} at the end")
        for line in problems:
            print("FAIL:", line)
        print(f"{name}: {'FAIL' if problems else 'PASS'}", flush=True)
    if args.json:
        args.json.write_text(json.dumps(out, indent=2))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
