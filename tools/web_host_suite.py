#!/usr/bin/env python3
"""KOs Browser's offline host regressions (#173, kernel/docs/browser-maintenance.md).

Builds and runs every host test of the web engine with AddressSanitizer and
UndefinedBehaviorSanitizer: URL, HTTP, DOM, CSS, layout, media, the
renderer's script finder and policy, the egress rules and the corpus with
its deterministic mutations. Nothing here reaches the network.

    python3 tools/web_host_suite.py [--build DIR] [--only NAME ...] [--list]

Exit status 0 only if every selected suite built and passed. The QuickJS
suites (js_dom_test, js_math_test, js_test262) and the mbedTLS suites keep
their own drivers: they need the i386 cross build or pinned archives.
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
U = "kernel/user/"
SAN = ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
       "-fno-pie", "-no-pie"]
WARN = ["-Wall", "-Wextra", "-Werror"]
ENGINE = [U + f for f in ("web_dom.c", "web_utf8.c", "web_css.c", "web_layout.c", "web_font.c")]

# name -> (compiler, flags, sources, arguments)
SUITES = {
    "url": ("cc", ["-std=c99", "-pedantic", *WARN, *SAN, "-I", "kernel/user"],
            [U + "web_url.c", "tools/tests/web_url_test.c"], []),
    "http": ("cc", ["-std=c99", "-pedantic", *WARN, *SAN, "-I", "kernel/user"],
             [U + "web_http.c", U + "web_url.c", "tools/tests/web_http_test.c"], []),
    "dom": ("cc", ["-std=c11", *WARN, *SAN, "-I", "kernel/include"],
            [U + "web_dom.c", U + "web_utf8.c", "tools/tests/web_dom_test.c"], []),
    "css": ("cc", ["-std=c11", *WARN, *SAN, "-I", "kernel/include"],
            [U + "web_css.c", U + "web_dom.c", U + "web_utf8.c", "tools/tests/web_css_test.c"], []),
    "page-css": ("cc", ["-std=c11", *WARN, *SAN, "-I", "kernel/include", "-I", "kernel/user"],
                 [U + "web_page_css.c", U + "web_css.c", U + "web_dom.c", U + "web_utf8.c",
                  "tools/tests/web_page_css_test.c"], []),
    "layout": ("cc", ["-std=c11", *WARN, *SAN, "-I", "kernel/include", "-I", "kernel/user"],
               [*ENGINE, "tools/tests/web_layout_test.c"], []),
    "media": ("cc", ["-std=c11", *WARN, *SAN, "-I", "kernel/include", "-I", "kernel/user"],
              [*ENGINE, U + "web_url.c", U + "web_assets.c", U + "web_image.c",
               "tools/tests/web_media_test.c"], []),
    "renderer-policy": ("cc", ["-std=c11", *WARN, *SAN, "-I", "kernel/include"],
                        ["tools/tests/web_renderer_policy_test.c"], []),
    "script-finder": ("cc", ["-std=c11", *WARN, *SAN, "-I", "kernel/include", "-I", "kernel/user"],
                      ["tools/tests/webrender_js_scan_test.c", U + "webrender_js.c"], []),
    "egress": ("c++", ["-std=c++17", *WARN, "-I", "kernel/include"],
               ["tools/tests/browser_egress_test.cpp"], []),
    "egress-lab": ("c++", ["-std=c++17", *WARN, "-DKOS_WEB_FETCH_LAB", "-I", "kernel/include"],
                   ["tools/tests/browser_egress_test.cpp"], []),
    "corpus": ("cc", ["-std=c11", *WARN, *SAN, "-I", "kernel/include", "-I", "kernel/user"],
               [*ENGINE, U + "web_url.c", U + "web_http.c", U + "web_page_css.c", "tools/tests/web_corpus_test.c",
                "tools/tests/web_corpus_net.c"],
               ["tools/tests/web_corpus"]),
}


def run_suite(name, build, timeout):
    cc, flags, sources, args = SUITES[name]
    exe = build / f"web-{name}"
    t0 = time.monotonic()
    compile_cmd = [sys.executable, "-B", str(ROOT / "tools/ci_compile.py"), cc, *flags,
                   *sources, "-o", str(exe)]
    r = subprocess.run(compile_cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode:
        return False, f"build failed\n{r.stdout}{r.stderr}", time.monotonic() - t0
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0",
               UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1")
    try:
        r = subprocess.run([str(exe), *args], cwd=ROOT, capture_output=True, text=True,
                           timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        return False, f"timed out after {timeout} s", time.monotonic() - t0
    out = (r.stdout + r.stderr).strip()
    return r.returncode == 0, out, time.monotonic() - t0


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--build", type=Path, help="directory for the test binaries")
    p.add_argument("--only", nargs="+", choices=sorted(SUITES), help="run only these suites")
    p.add_argument("--list", action="store_true", help="list the suites and exit")
    p.add_argument("--timeout", type=int, default=120, help="seconds per suite run")
    a = p.parse_args()
    if a.list:
        print("\n".join(SUITES))
        return 0
    build = a.build or Path(tempfile.mkdtemp(prefix="kos-web-host-"))
    build.mkdir(parents=True, exist_ok=True)
    failed = []
    for name in a.only or SUITES:
        ok, out, secs = run_suite(name, build.resolve(), a.timeout)
        print(f"{'PASS' if ok else 'FAIL'} {name} ({secs:.1f} s)")
        if out and (not ok or os.environ.get("KOS_WEB_HOST_VERBOSE")):
            print("    " + out.replace("\n", "\n    "))
        if not ok:
            failed.append(name)
    print(f"web host suite: {len(failed)} failed" + (f": {' '.join(failed)}" if failed else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
