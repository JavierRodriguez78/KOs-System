#!/usr/bin/env python3
"""Validate inference on the virtual GPU: CPU, RAM, device memory and the
desktop's response (#280, kernel/docs/gpu_validation.md).

Three profiles, the same KOs, the same models of #279
(tools/fixtures/cpu_model_279) and the same steps:

  cpu    no 3D device: every model on KOs's CPU
  soft   VirGL on llvmpipe: "the GPU" is the host's CPU, and is named so
  gpu    VirGL on the host's GPU (WSL: Mesa d3d12 over D3D12)

Each profile boots twice, in alternate order (cpu soft gpu, then gpu soft
cpu); the second boot of each takes the sizes and the blocks in the
opposite order. Each boot:

  sizes    every model is loaded with `cpuadapt model file`: where `auto` puts
           it, what one inference costs KOs's CPU on each side, its latency
           on the device (forced there with `cpuadapt run gpu`), and the RAM
           and device memory it holds
  blocks   cube3d --software (the program in use) spins for BLOCK_S while the
           mouse moves, once per block: no model file, 6-64-64-5 forced on
           the CPU, the same forced on the device, and 6-256-256-5 in auto.
           Per block: KOs's CPU, input latency p95 and cube3d's frame time
           (the telemetry of #80), QEMU's CPU on the host, the CPU of QEMU's
           llvmpipe threads, and nvidia-smi

The host checks who computed: llvmpipe's threads run during the inferences
of soft, and gpu has no llvmpipe thread, QEMU holds D3D12 and the card's
memory grew when QEMU started.

  --long MIN   one boot of the gpu profile (or --long-profile) for that long:
               6-256-256-5 in auto, cube3d --hardware for CUBE_S of every
               CYCLE_S, the model reloaded every cycle. Checks that KOs's heap,
               free frames, its resources on the device and the card's memory
               do not grow, that the model does not switch to and fro, and
               that KOs always answers

All thresholds are below and were set before measuring.

usage: gpu_validation.py ISO SEED [--profiles cpu,soft,gpu] [--rounds 2] [--json FILE] [--busy]
       gpu_validation.py ISO SEED --long 30 [--long-profile gpu] [--json FILE] [--busy]
"""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_collect as C  # noqa: E402
import gpu_cpu_choice_test as G  # noqa: E402
import gpu_profile as P  # noqa: E402
from cpu_telemetry_test import adapt_mode, parse, wait  # noqa: E402

FIXTURES = Path(__file__).resolve().parent / "fixtures" / "cpu_model_279"
PROFILES = {"cpu": ("cpu", None), "soft": ("soft-copy", "llvmpipe"), "gpu": ("gpu-copy", "gpu")}
# Disk name (8.3) -> hidden layers, smallest first
SIZES = {"m8": (8,), "m16": (16,), "m24": (24,), "m32": (32,), "m64": (64,), "m16x16": (16, 16),
         "m32x32": (32, 32), "m64x64": (64, 64), "m128x128": (128, 128), "m256x256": (256, 256)}
MID, BIG = "m64x64", "m256x256"
STATES = ("none", "cpu", "gpu", "big")
ORDERS = (("none", "cpu", "gpu", "big", "big", "gpu", "cpu", "none"),
          ("big", "gpu", "cpu", "none", "none", "cpu", "gpu", "big"))
BLOCK_S, SKIP = 24, 3                   # a block's seconds, and windows left out at its start
CYCLE_S, CUBE_S = 150, 40               # --long

# ---- Thresholds, set before measuring (2026-12-22) ----
WORTH = 2.0             # the device is worth it for a size: it costs KOs's CPU WORTH times less than the CPU does
LATE_MS = 300.0         # ... and its latency stays under the service's deadline
INPUT_MS = 5.0          # a block with inferences: input p95 at most this much above the blocks without
FRAME = 1.25            # ... the program's frame time at most this many times as long
KOS_CPU_PTS = 3.0       # ... KOs's busy CPU at most this many points higher
HOST_CORES = 0.25       # ... QEMU on the host at most this many cores more
GPU_RAM_KIB = 64        # a model on the device holds at most this much of KOs's RAM (its resources' backing)
DEVICE_X = 2.5          # ... and at most this many times its weights' bytes in device memory
LLVMPIPE_MS = 5.0       # soft: llvmpipe's threads ran at least this much more in a block with inferences on "the GPU"
LEAK_HEAP_KIB = 64      # --long: growth from the end of the first cycle to the end of the last
LEAK_FREE_KIB = 512     #   free frames
LEAK_CARD_MIB = 32      #   the card's used memory
CHANGES_PER_CUBE = 2    # --long: changes of side per cube3d drawing (off the device and back)


def disk(seed, work):
    out = work / "seed.img"
    out.write_bytes(seed.read_bytes())
    adapt_mode(out, "observe")               # the GPU is measured with the quota left alone
    files = []
    for name, hidden in SIZES.items():
        src = FIXTURES / f"cpu_model_6-{'-'.join(map(str, hidden))}-5.mdl"
        dst = work / f"{name}.mdl"
        dst.write_bytes(src.read_bytes())
        files.append(str(dst))
    subprocess.run(["mcopy", "-i", str(out), *files, "::/"], check=True, env=dict(os.environ, MTOOLS_NO_VFAT="1"))
    return out


def params(hidden):
    widths = (6, *hidden, 5)
    return sum(a * b + b for a, b in zip(widths, widths[1:]))


def threads(pid):
    """CPU time (ns) of QEMU's llvmpipe threads, and of the whole process"""
    soft = 0
    for t in Path(f"/proc/{pid}/task").iterdir():
        try:
            if (t / "comm").read_text().startswith("llvmpipe"):
                soft += int((t / "schedstat").read_text().split()[0])
        except (OSError, ValueError, IndexError):
            pass
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    return soft, (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def has_llvmpipe(pid):
    return any((t / "comm").read_text().startswith("llvmpipe") for t in Path(f"/proc/{pid}/task").iterdir())


class Guest(G.Guest):
    def status(self, command="cpuadapt"):
        """The whole line, with the fields #280 added at its end"""
        for _ in range(3):
            s = super().status(command)
            if "gpu_device_kib" in s:
                return s
        raise RuntimeError(f"no heap or device fields: {s}")

    full = status

    def loaded(self, what, seconds=150):
        return self.until(lambda s: s["file_status"] not in ("loading", "no-model") and s["gpu"] != "loading" and
                          int(s["on_cpu"]) + int(s["on_gpu"]) + int(s["not_run"]) >= 3, what, seconds)

    def stat_samples(self, start, end=None):
        out = []
        for line in self.stat_lines()[start:end]:
            try:
                out += [x for x in parse([line]) if "cost_us" in x]
            except ValueError:
                pass
        return out


def set_state(g, state, gl, current):
    """Loads what the block needs; returns the model file now loaded"""
    if state == "none":
        if current:
            g.command("cpuadapt model none", G.STATUS)
            g.until(lambda s: s["file_status"] == "no-model" and s["model_gpu_kib"] == "0", "no model", 60)
        return None
    want = BIG if state == "big" else MID
    g.command(f"cpuadapt run {'auto' if state == 'big' else state}", G.STATUS)
    if current != want:
        g.command(f"cpuadapt model file /{want}.mdl", G.STATUS)
        g.loaded(want)
    if state == "big" and gl:
        g.until(lambda s: s["where"] == "gpu", "big on the device", 60)
    elif state in ("cpu", "gpu"):
        g.until(lambda s: s["place"] in ("forced", "cpu-too-slow") or s["where"] == "none", f"forced {state}", 30)
    return want


def block(g, state, gl, nv):
    before = g.full()
    start = len(g.stat_lines())
    soft0, own0 = threads(g.vm.pid)
    t0 = time.monotonic()
    g.typ(f"cube3d 320 240 --software --bench {BLOCK_S}")
    time.sleep(BLOCK_S + 4)
    t1 = time.monotonic()
    soft1, own1 = threads(g.vm.pid)
    end = len(g.stat_lines())
    time.sleep(3)                       # cube3d has quit and given the keys back
    after = g.full()
    good = [x for x in g.stat_samples(start, end)[SKIP:] if x["complete"]]
    inputs = [x["p95_us"] / 1000 for x in good if x["p95_us"] is not None]
    frames = [x["frame_us"] / 1000 for x in good if x["frames"]]
    card = nv.window(t0, t1)
    return {"state": state, "windows": len(good),
            "kos_cpu_pct": statistics.median(x["cpu_pct"] for x in good) if good else None,
            "input_ms": statistics.median(inputs) if inputs else None,
            "frame_ms": statistics.median(frames) if frames else None,
            "ram_free_kib": good[-1]["ram_free_kib"] if good else None,
            "host_cores": round((own1 - own0) / (t1 - t0), 3),
            "llvmpipe_ms": round((soft1 - soft0) / 1e6, 1),
            "card_load_pct": statistics.mean(x[1] for x in card) if card else None,
            "card_mib": max(x[2] for x in card) if card else None,
            "on_cpu": int(after["on_cpu"]) - int(before["on_cpu"]) if after["model_file"] == before["model_file"] else None,
            "on_gpu": int(after["on_gpu"]) - int(before["on_gpu"]) if after["model_file"] == before["model_file"] else None,
            "where": after["where"], "place": after["place"], "gpu_wait_us": int(after["gpu_wait_us"]),
            "heap_kib": int(after["heap_kib"]), "gpu_resource_kib": int(after["gpu_resource_kib"])}


def environment(gl, gpu_env):
    os.environ.pop("GALLIUM_DRIVER", None)
    if gl:
        os.environ.update(gpu_env if gl == "gpu" else {"GALLIUM_DRIVER": gl})


def boot(name, order, iso, seed, cpus, gpu_env):
    profile, gl = PROFILES[name]
    saved = dict(os.environ)
    environment(gl, gpu_env)
    nv = P.Telemetry()
    card_before = nv.query("memory.used")
    r = {"profile": name, "order": order, "card_before_mib": float(card_before) if card_before else None}
    try:
        with tempfile.TemporaryDirectory(prefix="kos-280-") as d:
            work = Path(d)
            image = disk(seed, work)
            (work / "vm").mkdir()
            nv.start()
            with Guest(iso, image, work / "vm", cpus, P.PROFILES[profile][0]) as g:
                wait(lambda: re.search(r"virtio-gpu(\.models|: models not run on the device)", g.log()), "the boot check", 120)
                host = C.HostLoad(g.vm.pid)
                r["boot"] = g.full()
                sizes = list(SIZES) if order == 0 else list(reversed(SIZES))
                r["sizes"] = {}
                for m in sizes:
                    g.command("cpuadapt run auto", G.STATUS)
                    g.command(f"cpuadapt model file /{m}.mdl", G.STATUS)
                    auto = g.loaded(m)
                    forced = None
                    if gl and auto["gpu"] == "ready":
                        g.command("cpuadapt run gpu", G.STATUS)
                        n = int(auto["on_gpu"])
                        forced = g.until(lambda s: int(s["on_gpu"]) >= n + 3, f"{m} forced on the device", 60)
                    r["sizes"][m] = {"auto": auto, "forced_gpu": forced}
                g.command("cpuadapt run auto", G.STATUS)
                g.command("cpuadapt model none", G.STATUS)
                g.until(lambda s: s["file_status"] == "no-model" and s["gpu_resources"] == r["boot"]["gpu_resources"],
                        "every model freed", 60)
                r["after_sizes"] = g.full()
                g.start_mouse()
                g.command("cpustat stream 3600", r"cpustat-stream: .*")
                r["blocks"], current = [], None
                for state in ORDERS[order]:
                    current = set_state(g, state, gl, current)
                    r["blocks"].append(block(g, state, gl, nv))
                r["final"] = g.full()
                r["others_cores"] = round(host.read(), 2)
                libs, _ = P.host_view(g.vm.pid)
                r["gpu_driver_loaded"] = sorted(lib for lib in libs if P.GPU_LIBS.search(lib))
                r["llvmpipe_threads"] = has_llvmpipe(g.vm.pid)
                r["card_during_mib"] = max((x[2] for x in nv.samples), default=None)
                r["renderer"] = (re.search(r'virtio-gpu\.host-renderer: "([^"]*)"', g.log()) or [None, None])[1]
                r["service_log"] = [line for line in g.log().splitlines() if line.startswith("CPU adaptive service")]
    finally:
        nv.finish()
        os.environ.clear()
        os.environ.update(saved)
    return r


def long_run(name, minutes, iso, seed, cpus, gpu_env):
    profile, gl = PROFILES[name]
    saved = dict(os.environ)
    environment(gl, gpu_env)
    nv = P.Telemetry()
    r = {"profile": name, "minutes": minutes, "cycles": []}
    try:
        with tempfile.TemporaryDirectory(prefix="kos-280-long-") as d:
            work = Path(d)
            image = disk(seed, work)
            (work / "vm").mkdir()
            nv.start()
            with Guest(iso, image, work / "vm", cpus, P.PROFILES[profile][0]) as g:
                wait(lambda: re.search(r"virtio-gpu(\.models|: models not run on the device)", g.log()), "the boot check", 120)
                g.start_mouse()
                g.command("cpustat stream 100000", r"cpustat-stream: .*")
                r["boot"] = g.full()
                end = time.monotonic() + minutes * 60
                while time.monotonic() < end:
                    t0 = time.monotonic()
                    c = {}
                    asked = time.monotonic()
                    g.command("cpuadapt model none", G.STATUS)
                    g.until(lambda s: s["file_status"] == "no-model", "no model", 60)
                    g.command(f"cpuadapt model file /{BIG}.mdl", G.STATUS)
                    g.loaded(BIG)
                    c["before_cube"] = g.until(lambda s: s["where"] == "gpu", "big on the device", 90)
                    g.typ(f"cube3d 320 240 --hardware --bench {CUBE_S}")
                    time.sleep(CUBE_S + 8)
                    c["after_cube"] = g.until(lambda s: s["where"] == "gpu", "back on the device", 90)
                    c["answer_s"] = round(time.monotonic() - asked, 1)
                    rest = CYCLE_S - (time.monotonic() - t0)
                    if rest > 0:
                        time.sleep(rest)
                    c["end"] = g.full()
                    samples = g.stat_samples(-5)
                    c["ram_free_kib"] = samples[-1]["ram_free_kib"] if samples else None
                    c["card_mib"] = nv.query("memory.used")
                    r["cycles"].append(c)
                    print(f"  cycle {len(r['cycles'])}: on_gpu={c['end']['on_gpu']} changes={c['end']['changes']} "
                          f"heap={c['end']['heap_kib']} KiB free={c['ram_free_kib']} KiB resources={c['end']['gpu_resources']} "
                          f"({c['end']['gpu_resource_kib']} KiB) card={c['card_mib']} MiB", flush=True)
                libs, _ = P.host_view(g.vm.pid)
                r["gpu_driver_loaded"] = sorted(lib for lib in libs if P.GPU_LIBS.search(lib))
                r["lost"] = [line for line in g.log().splitlines() if "gave no scores" in line or "was lost" in line]
    finally:
        nv.finish()
        os.environ.clear()
        os.environ.update(saved)
    return r


def summary(boots):
    """Per profile: the sizes (medians over boots) and the blocks' medians per state"""
    out = {}
    for name in PROFILES:
        bs = [b for b in boots if b["profile"] == name]
        if not bs:
            continue
        sizes = {}
        for m, hidden in SIZES.items():
            autos = [b["sizes"][m]["auto"] for b in bs]
            forced = [b["sizes"][m]["forced_gpu"] for b in bs if b["sizes"][m]["forced_gpu"]]
            med = lambda xs, k: statistics.median(int(x[k]) for x in xs) if xs else None  # noqa: E731
            sizes[m] = {"params": params(hidden), "where": sorted({x["where"] for x in autos}),
                        "place": sorted({x["place"] for x in autos}),
                        "cpu_us": med(autos, "cpu_infer_us"), "gpu_cpu_us": med(forced, "gpu_cpu_us"),
                        "gpu_wait_us": med(forced, "gpu_wait_us"),
                        "ram_kib_auto": med(autos, "model_ram_kib"), "gpu_kib": med(forced, "model_gpu_kib"),
                        "resource_kib_on_gpu": med(forced, "gpu_resource_kib"),
                        "device_kib_on_gpu": med(forced, "gpu_device_kib")}
        states = {}
        for st in STATES:
            xs = [x for b in bs for x in b["blocks"] if x["state"] == st]
            states[st] = {k: statistics.median(v) if (v := [x[k] for x in xs if x[k] is not None]) else None
                          for k in ("kos_cpu_pct", "input_ms", "frame_ms", "host_cores", "llvmpipe_ms", "card_load_pct")}
            states[st]["runs"] = sorted({f"{x['where']}/{x['place']}" for x in xs})
            states[st]["inferences"] = sum((x["on_cpu"] or 0) + (x["on_gpu"] or 0) for x in xs)
        out[name] = {"sizes": sizes, "states": states}
    return out


def check(boots, s, times):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    for b in boots:
        name, gl = b["profile"], PROFILES[b["profile"]][1]
        tag = f"{name}/{b['order']}"
        expect(b["final"]["mode"] == "observe", f"{tag}: the service took charge")
        expect(b["after_sizes"]["heap_kib"] == b["boot"]["heap_kib"] or
               abs(int(b["after_sizes"]["heap_kib"]) - int(b["boot"]["heap_kib"])) <= 16,
               f"{tag}: heap after loading every size {b['boot']['heap_kib']} -> {b['after_sizes']['heap_kib']} KiB")
        expect(b["after_sizes"]["gpu_resource_kib"] == b["boot"]["gpu_resource_kib"], f"{tag}: device resources left after the sizes")
        expect(len(b["blocks"]) == len(ORDERS[0]) and all(x["windows"] >= BLOCK_S // 2 for x in b["blocks"]),
               f"{tag}: blocks {[x['windows'] for x in b['blocks']]}")
        expect(all(x["input_ms"] is not None and x["frame_ms"] is not None for x in b["blocks"]), f"{tag}: no input or frames")
        expect(b["boot"]["gpu_host"] == {"cpu": "-", "soft": "software", "gpu": "reported"}[name],
               f"{tag}: KOs names the host {b['boot']['gpu_host']}")
        # Who computed, from the host
        if name == "gpu":
            expect(bool(b["gpu_driver_loaded"]) and not b["llvmpipe_threads"], f"{tag}: not the host's GPU: {b['renderer']}")
            if b["card_before_mib"] is not None and b["card_during_mib"] is not None:
                expect(b["card_during_mib"] > b["card_before_mib"], f"{tag}: the card's memory did not grow")
        if name == "soft":
            expect(not b["gpu_driver_loaded"] and b["llvmpipe_threads"], f"{tag}: not llvmpipe: {b['renderer']}")
        for m, x in b["sizes"].items():
            a = x["auto"]
            expect(a["file_status"] == "ok", f"{tag}: {m} {a['file_status']}")
            if a["where"] == "gpu":
                expect(a["model_ram_kib"] == "0", f"{tag}: {m} on the device keeps {a['model_ram_kib']} KiB")
            if gl and x["forced_gpu"]:
                f = x["forced_gpu"]
                own = int(f["gpu_resource_kib"]) - int(b["boot"]["gpu_resource_kib"])
                expect(own <= GPU_RAM_KIB, f"{tag}: {m} on the device holds {own} KiB of RAM")
                weights = params(SIZES[m]) * 4 / 1024
                expect(int(f["model_gpu_kib"]) <= DEVICE_X * weights + 16, f"{tag}: {m} takes {f['model_gpu_kib']} KiB on the device")
            if not gl:
                expect(a["where"] in ("cpu", "none") and a["gpu"] == "no-device", f"{tag}: {m} without a device: {a['where']}")
    for name, p in s.items():
        st = p["states"]
        gl = PROFILES[name][1]
        if name == "soft":
            for k in ("gpu", "big"):
                expect((st[k]["llvmpipe_ms"] or 0) >= (st["none"]["llvmpipe_ms"] or 0) + LLVMPIPE_MS,
                       f"soft: llvmpipe did not compute the {k} blocks: {st[k]['llvmpipe_ms']} ms against {st['none']['llvmpipe_ms']}")
        if gl:
            expect(st["big"]["inferences"] > 0 and st["big"]["runs"] == ["gpu/gpu-free"], f"{name}: big {st['big']['runs']}")
            expect(st["gpu"]["inferences"] > 0, f"{name}: nothing ran forced on the device")
        expect(st["cpu"]["inferences"] > 0, f"{name}: nothing ran on the CPU")
        if not times:
            continue
        base = st["none"]
        for k in ("cpu", "gpu", "big"):
            x = st[k]
            if None in (x["input_ms"], base["input_ms"], x["frame_ms"], base["frame_ms"]):
                continue
            expect(x["input_ms"] <= base["input_ms"] + INPUT_MS, f"{name}/{k}: input p95 {base['input_ms']:.1f} -> {x['input_ms']:.1f} ms")
            expect(x["frame_ms"] <= base["frame_ms"] * FRAME, f"{name}/{k}: frame {base['frame_ms']:.1f} -> {x['frame_ms']:.1f} ms")
            expect(x["kos_cpu_pct"] <= base["kos_cpu_pct"] + KOS_CPU_PTS, f"{name}/{k}: KOs CPU {base['kos_cpu_pct']} -> {x['kos_cpu_pct']}%")
            expect(x["host_cores"] <= base["host_cores"] + HOST_CORES, f"{name}/{k}: host {base['host_cores']} -> {x['host_cores']} cores")
    return problems


def worth_from(sizes):
    """The smallest size from which the device costs KOs's CPU WORTH times
    less for every larger size, with its latency under LATE_MS"""
    ok = [m for m, x in sizes.items() if x["gpu_cpu_us"] and x["cpu_us"] and
          x["cpu_us"] >= WORTH * x["gpu_cpu_us"] and x["gpu_wait_us"] / 1000 <= LATE_MS]
    by = sorted(sizes, key=lambda m: sizes[m]["params"])
    for i, m in enumerate(by):
        if all(n in ok for n in by[i:]):
            return m
    return None


def check_long(r):
    problems = []
    cs = r["cycles"]
    if len(cs) < 3:
        return [f"only {len(cs)} cycles"]
    first, last = cs[0], cs[-1]
    grow = lambda k: int(last["end"][k]) - int(first["end"][k])  # noqa: E731
    if grow("heap_kib") > LEAK_HEAP_KIB:
        problems.append(f"the heap grew {grow('heap_kib')} KiB")
    if first["ram_free_kib"] is not None and last["ram_free_kib"] is not None and \
            first["ram_free_kib"] - last["ram_free_kib"] > LEAK_FREE_KIB:
        problems.append(f"free frames fell {first['ram_free_kib'] - last['ram_free_kib']} KiB")
    if any(c["end"]["gpu_resources"] != first["end"]["gpu_resources"] or
           c["end"]["gpu_resource_kib"] != first["end"]["gpu_resource_kib"] for c in cs):
        problems.append("the device's resources changed: " + ", ".join(f"{c['end']['gpu_resources']}/{c['end']['gpu_resource_kib']}" for c in cs))
    if first["card_mib"] and last["card_mib"] and float(last["card_mib"]) - float(first["card_mib"]) > LEAK_CARD_MIB:
        problems.append(f"the card's memory grew {float(last['card_mib']) - float(first['card_mib']):.0f} MiB")
    for i, c in enumerate(cs):
        changes = int(c["after_cube"]["changes"]) - int(c["before_cube"]["changes"])
        if changes > CHANGES_PER_CUBE:
            problems.append(f"cycle {i + 1}: {changes} changes during cube3d")
        if int(c["end"]["on_gpu"]) <= int(c["before_cube"]["on_gpu"]):
            problems.append(f"cycle {i + 1}: no inference on the device after cube3d")
        if int(c["end"]["gpu_failures"]):
            problems.append(f"cycle {i + 1}: {c['end']['gpu_failures']} failures")
    if r["lost"]:
        problems.append(f"lost: {r['lost'][:3]}")
    return problems


def report(boots, s):
    for b in boots:
        print(f"\n{b['profile']}/{b['order']}: {b['renderer']}; KOs: gpu_host={b['boot']['gpu_host']}; "
              f"QEMU's GPU driver {b['gpu_driver_loaded'] or 'none'}, llvmpipe threads {b['llvmpipe_threads']}; "
              f"card {b['card_before_mib']} -> {b['card_during_mib']} MiB; others {b['others_cores']} cores")
        for x in b["blocks"]:
            print("  " + " ".join(f"{k}={v}" for k, v in x.items()))
    for name, p in s.items():
        print(f"\n{name}: sizes (median of boots)")
        print("  model      params  where       cpu_us  gpu_cpu_us  gpu_wait_us  ram_kib  gpu_kib  res_kib  dev_kib")
        for m, x in p["sizes"].items():
            print(f"  {m:9} {x['params']:7}  {','.join(x['where']):10} {x['cpu_us']!s:>7} {x['gpu_cpu_us']!s:>11} "
                  f"{x['gpu_wait_us']!s:>12} {x['ram_kib_auto']!s:>8} {x['gpu_kib']!s:>8} {x['resource_kib_on_gpu']!s:>8} "
                  f"{x['device_kib_on_gpu']!s:>8}")
        if PROFILES[name][1]:
            print(f"  the device is worth it from: {worth_from(p['sizes'])}")
        print(f"{name}: blocks (median)")
        for st, x in p["states"].items():
            print(f"  {st:5} " + " ".join(f"{k}={v}" for k, v in x.items()))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--profiles", default="cpu,soft,gpu")
    p.add_argument("--rounds", type=int, default=2)
    p.add_argument("--cpus", type=int, default=2)
    p.add_argument("--long", type=float, help="minutes of the long run instead")
    p.add_argument("--long-profile", default="gpu")
    p.add_argument("--json", type=Path)
    p.add_argument("--busy", action="store_true", help="do not wait for the computer to be quiet: the checks hold, the times do not")
    args = p.parse_args()
    gpu_env = {"GALLIUM_DRIVER": "d3d12", "LD_LIBRARY_PATH": P.WSL_LIB} if os.path.isdir(P.WSL_LIB) else {}
    iso, seed = args.iso.resolve(), args.seed.resolve()
    if args.long:
        if not args.busy:
            C.wait_until_quiet()
        r = long_run(args.long_profile, args.long, iso, seed, args.cpus, gpu_env)
        problems = check_long(r)
        if args.json:
            args.json.write_text(json.dumps(r, indent=2))
        for line in problems:
            print("FAIL:", line)
        print(f"long {args.long_profile}: {'FAIL' if problems else 'PASS'}")
        return 1 if problems else 0
    names = args.profiles.split(",")
    boots = []
    for rnd in range(args.rounds):
        for name in (names if rnd % 2 == 0 else list(reversed(names))):
            for attempt in range(3):
                if not args.busy:
                    C.wait_until_quiet()
                b = boot(name, rnd % 2, iso, seed, args.cpus, gpu_env)
                if args.busy or b["others_cores"] <= C.HostLoad.MAX_CORES:
                    break
                print(f"{name}: other work used the computer, again", flush=True)
            else:
                sys.exit("no quiet run in 3 attempts")
            boots.append(b)
            print(f"{name}/{rnd % 2}: done", flush=True)
            if args.json:
                args.json.write_text(json.dumps({"boots": boots}, indent=2))
    s = summary(boots)
    problems = check(boots, s, not args.busy)
    report(boots, s)
    if args.json:
        args.json.write_text(json.dumps({"boots": boots, "summary": s,
                                         "worth_from": {n: worth_from(x["sizes"]) for n, x in s.items() if PROFILES[n][1]},
                                         "problems": problems}, indent=2))
    for line in problems:
        print("FAIL:", line)
    print("PASS" if not problems else "FAIL")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
