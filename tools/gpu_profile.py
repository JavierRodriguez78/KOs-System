#!/usr/bin/env python3
"""Measure cube3d on the CPU and on QEMU's VirGL, and check on the host which
renderer really draws (#53, kernel/docs/virtio_gpu.md#host-gpu-or-host-cpu).

Each profile boots KOs in QEMU (LEGACY entry: cube3d is a Ring 0 program) on
a fresh copy of the seed disk, lets a desktop entry run
`cube3d W H --bench S --log /home/gpu.txt`, and reads that line back.

Profiles:
  cpu           no virtio-gpu: the CPU renderer
  soft-copy     VirGL on llvmpipe (the host's CPU), frames copied back
  soft-scanout  VirGL on llvmpipe, the desktop on the device (no copy)
  gpu-copy      VirGL on the host's GPU, frames copied back
  gpu-scanout   VirGL on the host's GPU, the desktop on the device

The guest only names the renderer QEMU reports. The host side checks it
separately: the Mesa driver QEMU loaded (from /proc/PID/maps), the device
files it opened, and, with nvidia-smi, the GPU's load and memory while the
bench runs against a baseline taken before QEMU started. Only a profile whose
renderer is not software, whose QEMU loaded a GPU driver and whose GPU got
busier counts as drawn by a physical GPU.

usage: gpu_profile.py ISO SEED [--profiles cpu,gpu-copy,...] [--size 640x480]
                      [--seconds 20] [--cpus 2] [--json FILE]
On WSL the GPU profiles use Mesa's d3d12 driver (GALLIUM_DRIVER=d3d12 with
/usr/lib/wsl/lib); elsewhere Mesa's own choice for /dev/dri (--gpu-env to
override, e.g. --gpu-env GALLIUM_DRIVER=radeonsi).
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

WSL_LIB = "/usr/lib/wsl/lib"
LOG = "/home/gpu.txt"
SOFTWARE = ("llvmpipe", "softpipe", "swrast", "software rasterizer", "lavapipe")
# Libraries that only a hardware driver loads into QEMU: Mesa's d3d12 with
# Windows' D3D12 (WSL), or NVIDIA's own GL. Not libdrm_amdgpu/libdrm_intel:
# Mesa links them always. Mesa's Linux drivers live inside libgallium, so on
# Linux the libraries cannot tell them from llvmpipe: there the renderer
# string and the GPU's load decide.
GPU_LIBS = re.compile(r"lib(d3d12|d3d12core|dxcore|nvidia-glcore|nvidia-eglcore|GLX_nvidia|EGL_nvidia)[^/]*\.so")
GALLIUM = re.compile(r"libgallium[^/]*\.so")
SOFT_LIBS = re.compile(r"libLLVM[^/]*\.so")   # listed: llvmpipe's code generator

PROFILES = {
    "cpu": (["-vga", "std"], "none", False),
    "soft-copy": (["-vga", "std", "-device", "virtio-gpu-gl-pci"], "egl-headless", False),
    "soft-scanout": (["-vga", "none", "-device", "virtio-vga-gl"], "egl-headless", False),
    "gpu-copy": (["-vga", "std", "-device", "virtio-gpu-gl-pci"], "egl-headless", True),
    "gpu-scanout": (["-vga", "none", "-device", "virtio-vga-gl"], "egl-headless", True),
}


def wait(check, what, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(0.25)
    raise RuntimeError(f"timed out: {what}")


class Telemetry:
    """nvidia-smi samples (time, GPU load %, memory MiB) in a thread"""

    def __init__(self):
        self.tool = shutil.which("nvidia-smi") or (f"{WSL_LIB}/nvidia-smi" if os.path.exists(f"{WSL_LIB}/nvidia-smi") else None)
        self.samples, self.stop, self.thread = [], threading.Event(), None
        self.name = self.query("name")

    def query(self, fields):
        if not self.tool:
            return None
        try:
            out = subprocess.run([self.tool, f"--query-gpu={fields}", "--format=csv,noheader,nounits"],
                                 capture_output=True, text=True, timeout=5).stdout.strip()
        except (OSError, subprocess.TimeoutExpired):
            return None
        return out.splitlines()[0].strip() if out else None

    def start(self):
        if not self.tool:
            return
        def loop():
            while not self.stop.is_set():
                line = self.query("utilization.gpu,memory.used")
                if line:
                    try:
                        load, mem = (float(v) for v in line.split(","))
                        self.samples.append((time.monotonic(), load, mem))
                    except ValueError:
                        pass
                self.stop.wait(0.5)
        self.thread = threading.Thread(target=loop, daemon=True)
        self.thread.start()

    def finish(self):
        self.stop.set()
        if self.thread:
            self.thread.join(timeout=10)

    def window(self, t0, t1):
        return [s for s in self.samples if t0 <= s[0] <= t1]


def host_view(pid):
    """The renderer libraries and device files QEMU has open"""
    libs, devs = set(), set()
    try:
        for line in Path(f"/proc/{pid}/maps").read_text().splitlines():
            path = line.split()[-1] if len(line.split()) >= 6 else ""
            name = os.path.basename(path)
            if GPU_LIBS.search(name) or SOFT_LIBS.search(name) or name.startswith("libgallium"):
                libs.add(name)
        for fd in Path(f"/proc/{pid}/fd").iterdir():
            try:
                target = os.readlink(fd)
            except OSError:
                continue
            if target.startswith("/dev/") and not target.startswith(("/dev/null", "/dev/pts", "/dev/urandom")):
                devs.add(target)
    except OSError:
        pass
    return sorted(libs), sorted(devs)


def run_profile(name, iso, seed, work, args, gpu_env):
    devices, display, on_gpu = PROFILES[name]
    disk, qmp, serial = work / "disk.img", work / "qmp.sock", work / "serial.log"
    shutil.copyfile(seed, disk)
    entry = work / "gpuprof.desktop"
    w, h = args.size
    entry.write_text("[Desktop Entry]\nName=GPU profile\n"
                     f"Exec=/bin/cube3d.elf {w} {h} --bench {args.seconds} --log {LOG}\n"
                     "Type=Application\nTerminal=true\nX-KOS-Autostart=true\nX-KOS-Priority=99\n")
    subprocess.run(["mcopy", "-o", "-i", str(disk), str(entry), "::/USR/SHARE/DESKTOP/"], check=True)

    env = dict(os.environ)
    env.pop("GALLIUM_DRIVER", None)
    if display == "egl-headless":
        env.update(gpu_env if on_gpu else {"GALLIUM_DRIVER": "llvmpipe"})
    cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "512", "-smp", str(args.cpus),
           "-boot", "d", "-cdrom", str(iso), "-drive", f"file={disk},format=raw,if=ide",
           "-display", display, "-nic", "none", "-monitor", "none", "-machine", "usb=off",
           "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off", *devices]

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    def result():
        out = subprocess.run(["mtype", "-i", str(disk), "::" + LOG], capture_output=True, text=True)
        return out.stdout.strip() if out.returncode == 0 and "lost=" in out.stdout else None

    tele = Telemetry()
    tele.start()
    time.sleep(4)                                    # baseline: before QEMU runs
    t_boot = time.monotonic()
    record = {"profile": name, "qemu_devices": " ".join(devices), "display": display,
              "gallium": env.get("GALLIUM_DRIVER", "default") if display == "egl-headless" else "-"}
    with subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL, stderr=open(work / "qemu.err", "w")) as vm:
        try:
            wait(qmp.exists, "QMP socket", 20)
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(10)
                sock.connect(str(qmp))
                stream = sock.makefile("rwb")
                json.loads(stream.readline())

                def q(cmd_name, **a):
                    stream.write(json.dumps({"execute": cmd_name, "arguments": a}).encode() + b"\n")
                    stream.flush()
                    while True:
                        reply = json.loads(stream.readline())
                        if "error" in reply:
                            raise RuntimeError(reply["error"])
                        if "return" in reply:
                            return reply["return"]

                def key(code):
                    q("send-key", keys=[{"type": "qcode", "data": code}], **{"hold-time": 45})
                    time.sleep(0.16)

                q("qmp_capabilities")
                time.sleep(2.5)
                for code in ("down", "down", "down", "ret"):      # GRUB: the LEGACY graphics entry
                    key(code)
                wait(lambda: "BOOT STAGE: Complete" in log(), "kernel startup", 120)
                if "exec=legacy" not in log() and "LEGACY" not in log():
                    print(f"{name}: warning: LEGACY mode not seen in the boot log", file=sys.stderr)
                for code in ("tab", *"root", "ret"):
                    key(code)
                t_login = time.monotonic()
                line = wait(result, "cube3d's result", 150 + args.seconds)
                t_done = time.monotonic()
                record["host_libs"], record["host_devices"] = host_view(vm.pid)
                q("quit")
                vm.wait(timeout=20)
        except Exception:
            print(log()[-6000:], file=sys.stderr)
            raise
        finally:
            tele.finish()
            if vm.poll() is None:
                vm.send_signal(signal.SIGTERM)
                vm.wait(timeout=10)

    fields = dict(kv.split("=", 1) for kv in line.split()[1:] if "=" in kv)
    record.update({k: fields.get(k) for k in ("size", "backend", "frames", "count", "lost")})
    for k in ("frame_us", "render_us", "present_us", "ms"):
        record[k] = int(fields.get(k, "0"))
    record["fps"] = round(int(record["count"]) * 1000 / record["ms"], 1) if record["ms"] else 0
    renderer = re.search(r'virtio-gpu\.host-renderer: "([^"]*)"', log())
    record["guest_renderer"] = renderer.group(1) if renderer else None
    record["boot_s"] = round(t_login - t_boot, 1)

    # Host telemetry: before QEMU, and while the bench ran (the last S seconds
    # before its result was seen, less a margin for polling)
    base = tele.window(t_boot - 4.5, t_boot)
    busy = tele.window(t_done - args.seconds + 1, t_done - 2.5)
    record["host_gpu"] = tele.name
    if base and busy:
        record["host_gpu_load_idle"] = round(statistics.mean(s[1] for s in base), 1)
        record["host_gpu_load_bench"] = round(statistics.mean(s[1] for s in busy), 1)
        record["host_gpu_mem_idle"] = round(statistics.mean(s[2] for s in base))
        record["host_gpu_mem_bench"] = round(statistics.mean(s[2] for s in busy))
    record["verdict"] = verdict(record)
    return record


def verdict(r):
    if r["backend"] != "device":
        return "CPU renderer"
    rend = (r["guest_renderer"] or "").lower()
    if any(s in rend for s in SOFTWARE):
        return "VirGL on the host CPU: not hardware"
    gpu_lib = any(GPU_LIBS.search(l) for l in r["host_libs"])
    render_node = any(d.startswith("/dev/dri/render") for d in r["host_devices"])
    if not gpu_lib and not (render_node and any(GALLIUM.search(l) for l in r["host_libs"])):
        return "VirGL, no GPU driver seen in QEMU: not proven"
    if "host_gpu_load_bench" not in r:
        return "VirGL with a GPU driver, no host telemetry: not proven"
    load = r["host_gpu_load_bench"] - r["host_gpu_load_idle"]
    mem = r["host_gpu_mem_bench"] - r["host_gpu_mem_idle"]
    if load >= 5 or mem >= 32:              # the desktop moves the load by about 3 points
        return f"physical GPU confirmed (load +{load:.0f} points, memory +{mem} MiB)"
    return f"VirGL with a GPU driver, GPU not busier (load +{load:.0f}, memory +{mem} MiB): not proven"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--profiles", default="cpu,soft-copy,soft-scanout,gpu-copy,gpu-scanout")
    p.add_argument("--size", default="640x480")
    p.add_argument("--seconds", type=int, default=20)
    p.add_argument("--cpus", type=int, default=2)
    p.add_argument("--json", type=Path)
    p.add_argument("--gpu-env", action="append", default=[], metavar="NAME=VALUE")
    args = p.parse_args()
    args.size = tuple(int(v) for v in args.size.lower().split("x"))
    gpu_env = dict(kv.split("=", 1) for kv in args.gpu_env)
    if not gpu_env and os.path.isdir(WSL_LIB):
        gpu_env = {"GALLIUM_DRIVER": "d3d12",
                   "LD_LIBRARY_PATH": WSL_LIB + (":" + os.environ["LD_LIBRARY_PATH"] if os.environ.get("LD_LIBRARY_PATH") else "")}
    names = [n.strip() for n in args.profiles.split(",") if n.strip()]
    for n in names:
        if n not in PROFILES:
            raise SystemExit(f"unknown profile {n}: {', '.join(PROFILES)}")

    records = []
    for n in names:
        with tempfile.TemporaryDirectory(prefix=f"kos-gpu-{n}-") as d:
            print(f"== {n}", flush=True)
            r = run_profile(n, args.iso.resolve(), args.seed.resolve(), Path(d), args, gpu_env)
            records.append(r)
            print(f"   {r['backend']} ({r['frames']}), renderer {r['guest_renderer'] or '-'}: {r['fps']} fps, "
                  f"render {r['render_us'] / 1000:.1f} ms, present {r['present_us'] / 1000:.1f} ms; {r['verdict']}",
                  flush=True)
            print(f"   host: {', '.join(r['host_libs']) or 'no renderer libraries'}; "
                  f"devices {', '.join(r['host_devices']) or '-'}", flush=True)

    print("\n| Profile | Renderer (guest) | Frames | fps | Frame | Render | Present | Host GPU load | Verdict |")
    print("| --- | --- | --- | --- | --- | --- | --- | --- | --- |")
    for r in records:
        load = (f"{r['host_gpu_load_idle']:.0f}% → {r['host_gpu_load_bench']:.0f}%"
                if "host_gpu_load_bench" in r else "-")
        print(f"| {r['profile']} | {r['guest_renderer'] or 'CPU (KOs)'} | {r['frames']} | {r['fps']} | "
              f"{r['frame_us'] / 1000:.1f} ms | {r['render_us'] / 1000:.1f} ms | {r['present_us'] / 1000:.1f} ms | "
              f"{load} | {r['verdict']} |")
    if args.json:
        args.json.write_text(json.dumps(records, indent=2))


if __name__ == "__main__":
    main()
