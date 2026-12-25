#!/usr/bin/env python3
"""Model files run on the virtual GPU (#277, kernel/docs/gpu_compute.md#models-on-the-gpu).

Each profile boots KOs in QEMU, reads the boot check's line from the serial
log, then runs `gpucompute model` in a terminal: shapes from today's 101
parameters to about a million, on the device and on the CPU. It checks that
every inference's scores agree with the CPU's, that only the inputs and the
scores moved, that non-finite inputs and scores propose nothing, and on the
host who computed. Profiles run one at a time: nothing else should use the
computer.

  soft   TCG, VirGL on llvmpipe
  gpu    TCG, VirGL on the host's GPU (WSL: D3D12)
  none   no virtio-gpu: the boot check says so and the CPU computes

usage: gpu_model_test.py ISO SEED [--profiles none,soft,gpu] [--json FILE] [--busy]
"""
import argparse
import json
import os
from pathlib import Path
import re
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gpu_profile as P  # noqa: E402
from cpu_model_collect import wait_until_quiet  # noqa: E402
from cpu_telemetry_test import wait  # noqa: E402
from gpu_compute_profile import Guest  # noqa: E402

PROFILES = {"soft": "llvmpipe", "gpu": "gpu", "none": None}
MODELS = 5                  # shapes in gpucompute model, then the non-finite line


def run(name, iso, seed, cpus, gpu_env, quiet=True):
    gl = PROFILES[name]
    if quiet:
        wait_until_quiet()
    saved = dict(os.environ)
    os.environ.pop("GALLIUM_DRIVER", None)
    if gl:
        os.environ.update(gpu_env if gl == "gpu" else {"GALLIUM_DRIVER": gl})
    try:
        with tempfile.TemporaryDirectory(prefix="kos-model-") as work, Guest(iso, seed, Path(work), cpus, "tcg", gl) as d:
            wait(lambda: re.search(r"virtio-gpu(\.models|: models not run on the device)", d.log()) or not gl, "the boot check", 120)
            if "Execution mode: LEGACY" not in d.log():
                raise RuntimeError("legacy GPU laboratory boot not confirmed")
            d.typ("gpucompute model")
            wait(lambda: "gpucompute: done " in d.log(), "gpucompute model", 900)
            libs, _ = P.host_view(d.vm.pid)
            log = d.log()
    finally:
        os.environ.clear()
        os.environ.update(saved)
    boot = re.search(r"virtio-gpu(?:\.models|: models not run on the device)[^\n]*", log)
    rows = [{k: int(v) for k, v in re.findall(r"(\w+)=(\d+)\b", line)} |
            {"widths": re.search(r"widths=(\S+)", line)[1], "result": re.search(r'result="([^"]*)"', line)[1],
             "ok": line.rstrip().endswith(" ok")}
            for line in log.splitlines() if line.startswith("gpucompute: model widths=")]
    finite = re.search(r"gpucompute: model not_finite [^\n]*", log)
    host = re.search(r'gpucompute: host="([^"]*)"', log)
    state = re.search(r'gpucompute: model boot_check="([^"]*)"', log)
    done = re.search(r"gpucompute: model done right=(\d+) of=(\d+)", log)
    left = re.search(r"gpucompute: done right=\d+ of=\d+ resources_left=(\d+)", log)
    return {"profile": name, "renderer": host[1] if host else "-", "boot": boot[0] if boot else "",
            "boot_state": state[1] if state else None, "rows": rows, "not_finite": finite[0] if finite else "",
            "right": int(done[1]) if done else 0, "of": int(done[2]) if done else 0,
            "resources_left": int(left[1]) if left else None, "said_no": "the CPU computes" in log,
            "gpu_driver_loaded": sorted(lib for lib in libs if P.GPU_LIBS.search(lib))}


def check(r):
    gl = PROFILES[r["profile"]]
    if not gl:
        return [] if r["said_no"] and not r["rows"] and "no 3D device" in r["boot"] else [f"expected no 3D device: {r}"]
    problems = []
    if "virtio-gpu.models" not in r["boot"] or r["boot_state"] != "ready":
        problems.append(f"boot check: {r['boot']!r}, state {r['boot_state']}")
    if (r["right"], r["of"]) != (MODELS + 1, MODELS + 1) or len(r["rows"]) != MODELS:
        problems.append(f"{r['right']} right of {r['of']}, {len(r['rows'])} shapes")
    for x in r["rows"]:
        if not x["ok"] or x["agree"] != x["inferences"] or x["traffic_wrong"] or x["inferences"] != 20:
            problems.append(f"wrong: {x}")
    if not r["not_finite"].endswith(" ok"):
        problems.append(f"non-finite: {r['not_finite']!r}")
    if r["resources_left"]:
        problems.append(f"{r['resources_left']} resources left on the device")
    software = any(s in r["renderer"].lower() for s in P.SOFTWARE)
    if software != (gl == "llvmpipe") or bool(r["gpu_driver_loaded"]) != (gl == "gpu"):
        problems.append(f"not computed where asked: {r['renderer']}, {r['gpu_driver_loaded']}")
    return problems


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--profiles", default="none,soft,gpu")
    p.add_argument("--cpus", type=int, default=2)
    p.add_argument("--json", type=Path)
    p.add_argument("--busy", action="store_true",
                   help="do not wait for the computer to be quiet: the checks hold, the times do not")
    args = p.parse_args()
    gpu_env = {"GALLIUM_DRIVER": "d3d12", "LD_LIBRARY_PATH": P.WSL_LIB} if os.path.isdir(P.WSL_LIB) else {}
    out, failed = [], False
    for name in args.profiles.split(","):
        r = run(name, args.iso.resolve(), args.seed.resolve(), args.cpus, gpu_env, not args.busy)
        out.append(r)
        problems = check(r)
        failed |= bool(problems)
        print(f"\n{name}: {r['renderer']}; GPU driver in QEMU {r['gpu_driver_loaded'] or 'none'}")
        print(f"  boot: {r['boot']}")
        if r["rows"]:
            print("| Shape | Parameters | On the device | Load | First | GPU | CPU | Agree | Same action | Error |\n|" + "---|" * 10)
        for x in r["rows"]:
            ms = [f"{x[k] / 1000:.2f}" for k in ("load_us", "first_us", "gpu_us", "cpu_us")]
            print(f"| {x['widths']} | {x['params']:,} | {x['device_kib']:,} KiB | " + " | ".join(ms) +
                  f" | {x['agree']}/{x['inferences']} | {x['same_action']}/{x['inferences']} | {x['error_e9'] / 1e9:.1e} |")
        if r["not_finite"]:
            print("  " + r["not_finite"])
        for line in problems:
            print("FAIL:", line)
        print(f"{name}: {'FAIL' if problems else 'PASS'}", flush=True)
    if args.json:
        args.json.write_text(json.dumps(out, indent=2))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
