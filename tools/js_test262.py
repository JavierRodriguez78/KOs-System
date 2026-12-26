#!/usr/bin/env python3
"""Test262 for KOs's JavaScript engine (#162, kernel/docs/browser-js.md).

Builds the freestanding QuickJS library exactly as KOs's renderer links it
(tools/kos_js_lib.py), links it into tools/tests/js_test262_host.c (a static
i386 Linux program with no C library) and runs the declared subset of Test262
through it, with the renderer's heap and stack. Each test runs once in sloppy
and once in strict mode, as Test262's flags allow.

The declared subset (SUBSET below): ECMAScript scripts from test/built-ins,
test/language and test/annexB. Left out: modules (pages run classic scripts
only), Intl (test/intl402: KOs has no locale data), staging, the features of
SKIP_FEATURES, and multi-agent tests ($262.agent: a page has one thread).
Known failures are listed, with their reasons, in tools/js_test262_known.txt;
an unexpected failure or an unexpected pass fails the run.

Test262 comes from TEST262_URL at TEST262_COMMIT, the revision QuickJS
2026-06-04 was tested against, checked against TEST262_SHA256 and cached.

usage: js_test262.py [--test262 DIR] [--cache DIR] [--jobs N] [--filter TEXT]
                     [--write-known]
"""
import argparse
import hashlib
import os
from pathlib import Path
import queue
import re
import select
import shutil
import subprocess
import sys
import tarfile
import threading
import time
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
ARCHIVE = ROOT / "kernel" / "vendor" / "quickjs" / "quickjs-2026-06-04.tar.xz"
KNOWN = ROOT / "tools" / "js_test262_known.txt"
TEST262_COMMIT = "5c8206929d81b2d3d727ca6aac56c18358c8d790"
TEST262_URL = f"https://codeload.github.com/tc39/test262/tar.gz/{TEST262_COMMIT}"
TEST262_SHA256 = "d2bb9b620c0697ea1052ffb67cc77ad6a3bdb9ff0c9cfba95ac7f4f64b98014a"

# The renderer's limits (kernel/user/webrender_js.c); a test gets 10 s
HEAP_KIB, STACK_KIB, TIME_MS = 6144, 1024, 10000

SUBSET = ("test/built-ins", "test/language", "test/annexB")
# Test262's regExpUtils.js builds arrays of every code point, more than a
# page's heap holds; these directories run with HEAVY_HEAP_KIB
HEAVY = ("test/built-ins/RegExp/property-escapes/generated/", "test/built-ins/RegExp/CharacterClassEscapes/")
HEAVY_HEAP_KIB = 65536
EXCLUDE = ("test/built-ins/Temporal/",)
# Features QuickJS 2026-06-04 does not implement (its test262.conf), plus
# those a page cannot have
SKIP_FEATURES = {
    "arbitrary-module-namespace-names", "Array.fromAsync", "Atomics.waitAsync", "await-dictionary",
    "canonical-tz", "decorators", "explicit-resource-management", "immutable-arraybuffer", "import-bytes",
    "import-defer", "import-text", "joint-iteration", "legacy-regexp", "nonextensible-applies-to-private",
    "ShadowRealm", "source-phase-imports", "source-phase-imports-module-source", "tail-call-optimization",
    "Temporal",
    # a page loads no modules: import() has nothing to load
    "dynamic-import", "import-attributes", "json-modules", "import.meta", "top-level-await",
    # no Intl in KOs
    "Intl-enumeration", "intl-normative-optional", "Intl.DateTimeFormat-datetimestyle",
    "Intl.DateTimeFormat-dayPeriod", "Intl.DateTimeFormat-extend-timezonename",
    "Intl.DateTimeFormat-formatRange", "Intl.DateTimeFormat-fractionalSecondDigits", "Intl.DisplayNames",
    "Intl.DisplayNames-v2", "Intl.DurationFormat", "Intl.Era-monthcode", "Intl.ListFormat",
    "Intl.Locale", "Intl.Locale-info", "Intl.NumberFormat-unified", "Intl.NumberFormat-v3",
    "Intl.RelativeTimeFormat", "Intl.Segmenter",
}


def fetch_test262(cache):
    """The pinned Test262 tree under cache, downloaded once"""
    tree = cache / f"test262-{TEST262_COMMIT}"
    if (tree / "harness" / "assert.js").exists():
        return tree
    cache.mkdir(parents=True, exist_ok=True)
    tgz = cache / f"test262-{TEST262_COMMIT}.tar.gz"
    if not tgz.exists():
        print(f"Downloading Test262 {TEST262_COMMIT[:12]} ...", flush=True)
        part = tgz.with_suffix(".part")
        with urllib.request.urlopen(TEST262_URL, timeout=300) as r, open(part, "wb") as f:
            shutil.copyfileobj(r, f)
        os.replace(part, tgz)
    digest = hashlib.sha256(tgz.read_bytes()).hexdigest()
    if digest != TEST262_SHA256:
        tgz.unlink()
        raise SystemExit(f"Test262 archive: SHA-256 {digest}, expected {TEST262_SHA256}")
    prefix = f"test262-{TEST262_COMMIT}/"
    with tarfile.open(tgz) as tf:
        members = [m for m in tf.getmembers() if m.name.startswith(prefix) and (m.isfile() or m.isdir())
                   and m.name[len(prefix):].split("/")[0] in ("harness", "test")]
        tf.extractall(cache, members=members, filter="data")
    return tree


def build_runner(out):
    """libkosjs.a as the renderer links it, and the host runner around it"""
    out.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC", "gcc")
    subprocess.run([sys.executable, "-B", str(ROOT / "tools" / "kos_js_lib.py"), str(ARCHIVE), str(out),
                    "--cc", cc], check=True, stdout=subprocess.DEVNULL)
    jsflags = subprocess.check_output([sys.executable, "-B", str(ROOT / "tools" / "kos_js_lib.py"),
                                       "--print-flags", str(out), "--cc", cc], text=True).strip().split(";")
    plain = ["-m32", "-march=i386", "-O2", "-ffreestanding", "-fno-builtin", "-fno-pie", "-fno-pic",
             "-fno-stack-protector", "-Wall", "-Wextra", "-Werror"]
    objs = {"host.o": [*jsflags, "-Wall", "-Wextra", "-Werror", str(ROOT / "tools/tests/js_test262_host.c")],
            "string.o": [*plain, "-I", str(ROOT / "kernel/include"), str(ROOT / "kernel/src/lib/libc/string.c")],
            "crt.o": [*plain, str(ROOT / "kernel/user/tls_compiler_rt.c")]}
    for name, args in objs.items():
        subprocess.run([cc, *args, "-c", "-o", str(out / name)], check=True)
    exe = out / "js_test262_host"
    subprocess.run(["ld", "-m", "elf_i386", "-static", "--gc-sections", "-o", str(exe), str(out / "host.o"),
                    str(out / "libkosjs.a"), str(out / "string.o"), str(out / "crt.o")], check=True)
    return exe


FRONT = re.compile(r"/\*---(.*?)---\*/", re.S)


def metadata(text):
    """The few YAML fields Test262 runners need"""
    m = FRONT.search(text)
    meta = {"includes": [], "flags": [], "features": [], "negative": None}
    if not m:
        return meta
    key = None
    for line in re.split(r"\r\n|\r|\n", m.group(1)):
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        top = re.match(r"^([A-Za-z_]+):\s*(.*)$", line)
        if top:
            key, value = top.group(1), top.group(2).strip()
            if key in ("includes", "flags", "features"):
                if value.startswith("["):
                    meta[key] = [v.strip() for v in value.strip("[]").split(",") if v.strip()]
            elif key == "negative":
                meta["negative"] = {}
            continue
        if key in ("includes", "flags", "features") and stripped.startswith("- "):
            meta[key].append(stripped[2:].strip())
        elif key == "negative" and meta["negative"] is not None:
            sub = re.match(r"^\s+(phase|type):\s*(\S+)", line)
            if sub:
                meta["negative"][sub.group(1)] = sub.group(2)
    return meta


def collect(tree, filt):
    """(path, mode, source, meta, heap KiB) for each test run of the subset, and the skip count"""
    harness = {}

    def include(name):
        if name not in harness:
            harness[name] = (tree / "harness" / name).read_text(encoding="utf-8")
        return harness[name]

    runs, skipped = [], 0
    for d in SUBSET:
        for f in sorted((tree / d).rglob("*.js")):
            rel = f.relative_to(tree).as_posix()
            if "_FIXTURE" in rel or any(rel.startswith(e) for e in EXCLUDE) or (filt and filt not in rel):
                continue
            with open(f, encoding="utf-8", newline="") as fh:   # some tests are about CR and CR LF
                text = fh.read()
            meta = metadata(text)
            flags = set(meta["flags"])
            if ("module" in flags or "CanBlockIsTrue" in flags or "$262.agent" in text
                    or SKIP_FEATURES.intersection(meta["features"])):
                skipped += 1
                continue
            prelude = ""
            if "raw" not in flags:
                names = ["assert.js", "sta.js"] + (["doneprintHandle.js"] if "async" in flags else [])
                prelude = "".join(include(n) + "\n" for n in names + meta["includes"])
            modes = []
            if "onlyStrict" not in flags:
                modes.append("sloppy")
            if "noStrict" not in flags and "raw" not in flags:
                modes.append("strict")
            heap = HEAVY_HEAP_KIB if rel.startswith(HEAVY) else HEAP_KIB
            for mode in modes:
                src = ('"use strict";\n' if mode == "strict" else "") + prelude + text
                runs.append((rel, mode, src, meta, heap))
    return runs, skipped


def judge(meta, result, prints):
    """None for a pass, else why it failed"""
    neg = meta["negative"]
    kind, _, message = result.partition(" ")
    if neg:
        want = neg.get("type", "")
        if kind == "THROWN" and (message.startswith(want + ":") or message == want):
            return None
        return f"expected {neg.get('phase')} {want}, got {result}"
    if kind != "OK":
        return result
    if "async" in meta["flags"]:
        if "Test262:AsyncTestComplete" in prints:
            return None
        failure = [p for p in prints if "Test262:AsyncTestFailure" in p]
        return failure[0] if failure else "async test did not complete"
    return None


class Runner:
    """One js_test262_host process, restarted when it dies or hangs"""

    def __init__(self, exe, heap):
        self.exe = exe
        self.heap = heap
        self.proc = None

    def start(self):
        self.proc = subprocess.Popen([str(self.exe), str(self.heap), str(STACK_KIB), str(TIME_MS)],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.buf = b""

    def stop(self):
        if self.proc:
            self.proc.kill()
            self.proc.wait()
            self.proc = None

    def line(self, deadline):
        while b"\n" not in self.buf:
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.proc.stdout], [], [], left)[0]:
                return None
            chunk = os.read(self.proc.stdout.fileno(), 65536)
            if not chunk:
                return None
            self.buf += chunk
        line, _, self.buf = self.buf.partition(b"\n")
        return line.decode("utf-8", "replace")

    def run(self, src):
        if not self.proc:
            self.start()
        data = src.encode("utf-8")
        try:
            self.proc.stdin.write(b"0 %d\n" % len(data) + data)
            self.proc.stdin.flush()
        except BrokenPipeError:
            self.stop()
            return "BROKEN runner died", []
        prints = []
        deadline = time.monotonic() + TIME_MS / 1000 + 20
        while True:
            line = self.line(deadline)
            if line is None:
                self.stop()
                return "BROKEN runner hung or crashed", prints
            if line.startswith("PRINT"):
                prints.append(line[6:])
                continue
            if line.startswith("BROKEN"):
                self.stop()
            return line, prints


def load_known():
    known = {}
    if KNOWN.exists():
        for raw in KNOWN.read_text().splitlines():
            line = raw.split("#", 1)[0].strip()
            if line:
                path, mode = line.split()
                known[(path, mode)] = raw
    return known


def main():
    global HEAP_KIB
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--test262", type=Path, help="a Test262 checkout at TEST262_COMMIT")
    ap.add_argument("--cache", type=Path, default=Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache"))
                    / "kos-test262")
    ap.add_argument("--build", type=Path, help="where to build the runner (default: in the cache)")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    ap.add_argument("--filter", default="", help="only tests whose path contains this")
    ap.add_argument("--write-known", action="store_true", help="rewrite the known-failure list from this run")
    ap.add_argument("--heap-kib", type=int, default=0, help="the engine's heap (default: a page's)")
    args = ap.parse_args()
    if args.heap_kib:
        HEAP_KIB = args.heap_kib
    tree = args.test262 or fetch_test262(args.cache)
    exe = build_runner(args.build or args.cache / "build")
    runs, skipped = collect(tree, args.filter)
    heavy = sum(1 for r in runs if r[4] != HEAP_KIB)
    print(f"Test262 {TEST262_COMMIT[:12]}: {len(runs)} runs ({heavy} with a {HEAVY_HEAP_KIB // 1024} MiB heap, "
          f"the rest with a page's {HEAP_KIB // 1024} MiB), {skipped} tests skipped, {args.jobs} workers", flush=True)

    work = queue.Queue()
    for i, r in enumerate(runs):
        work.put((i, r))
    results = [None] * len(runs)
    started = time.monotonic()

    def worker():
        runners = {}
        while True:
            try:
                i, (rel, mode, src, meta, heap) = work.get_nowait()
            except queue.Empty:
                break
            runner = runners.setdefault(heap, Runner(exe, heap))
            result, prints = runner.run(src)
            results[i] = judge(meta, result, prints)
        for runner in runners.values():
            runner.stop()

    threads = [threading.Thread(target=worker) for _ in range(args.jobs)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()

    known = load_known() if not args.filter else {k: v for k, v in load_known().items() if args.filter in k[0]}
    failed = {(r[0], r[1]): why for r, why in zip(runs, results) if why}
    passed = len(runs) - len(failed)
    if args.write_known:
        lines = [f"{rel} {mode}  # {why[:150]}" for (rel, mode), why in sorted(failed.items())]
        KNOWN.write_text("# Test262 runs that KOs's JavaScript engine fails (tools/js_test262.py).\n"
                         "# Written by --write-known: explain each reason before committing it.\n\n"
                         + "\n".join(lines) + "\n")
        print(f"Wrote {len(lines)} known failures to {KNOWN.relative_to(ROOT)}")
    unexpected = {k: v for k, v in failed.items() if k not in known}
    fixed = [k for k in known if k not in failed and any(k == (r[0], r[1]) for r in runs)]
    for (rel, mode), why in sorted(unexpected.items()):
        print(f"FAIL {rel} ({mode}): {why}")
    for rel, mode in sorted(fixed):
        print(f"UNEXPECTED PASS {rel} ({mode}): remove it from {KNOWN.name}")
    elapsed = time.monotonic() - started
    ok = not unexpected and (not fixed or args.write_known)
    print(f"Test262 (declared subset): {'PASS' if ok else 'FAIL'} ({passed} of {len(runs)} runs passed, "
          f"{len(failed) - len(unexpected)} known failures, {len(unexpected)} unexpected, "
          f"{skipped} tests skipped, {elapsed:.0f} s)")
    return 0 if ok or args.write_known else 1


if __name__ == "__main__":
    sys.exit(main())
