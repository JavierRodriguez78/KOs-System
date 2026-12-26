#!/usr/bin/env python3
"""Accuracy of KOs's libm under JavaScript's Math (#162, kernel/user/js_math.c).

Runs Math's functions on random arguments in the host Test262 runner (the
renderer's exact i386 build, see tools/js_test262.py) and compares each result
with a 60-digit reference computed here with decimal. Every result must be
within one unit in the last place; exact cubes, powers and square roots must
be exact. Test262 checks the special values (NaN, infinities, signed zeros).

usage: js_math_test.py [--build DIR]
"""
import argparse
from decimal import Decimal, getcontext
import os
from pathlib import Path
import random
import struct
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import js_test262  # noqa: E402

getcontext().prec = 60
D = Decimal


def pi():
    def arctan_inv(n):
        x = D(1) / n
        x2, s, t, k = x * x, x, x, 1
        while True:
            t *= -x2
            k += 2
            if abs(t / k) < D(10) ** -70:
                return s
            s += t / k
    return 16 * arctan_inv(5) - 4 * arctan_inv(239)


PI = pi()


def sin(x):
    x = D(x) % (2 * PI)
    s, t, k = x, x, 1
    while abs(t) > D(10) ** -65:
        t *= -x * x / ((k + 1) * (k + 2))
        k += 2
        s += t
    return s


def cos(x):
    return sin(D(x) + PI / 2)


def atan(x):
    x = D(x)
    if abs(x) > 1:
        return (PI / 2 if x > 0 else -PI / 2) - atan(1 / x)
    # halve the argument twice: atan(x) = 2 atan(x / (1 + sqrt(1 + x^2)))
    y = x / (1 + (1 + x * x).sqrt())
    y = y / (1 + (1 + y * y).sqrt())
    s, t, k = y, y, 1
    while abs(t) > D(10) ** -65:
        t *= -y * y
        k += 2
        s += t / k
    return 4 * s


def atan2(y, x):
    if x > 0:
        return atan(D(y) / D(x))
    if x < 0:
        return atan(D(y) / D(x)) + (PI if y >= 0 else -PI)
    return PI / 2 if y > 0 else -PI / 2


def ln(x):
    return D(x).ln()


REFERENCE = {
    "sin": (sin, lambda r: r.uniform(-1e4, 1e4)),
    "cos": (cos, lambda r: r.uniform(-1e4, 1e4)),
    "tan": (lambda x: sin(x) / cos(x), lambda r: r.uniform(-100, 100)),
    "asin": (lambda x: atan(D(x) / (1 - D(x) * D(x)).sqrt()) if abs(x) < 1 else None, lambda r: r.uniform(-0.999, 0.999)),
    "acos": (lambda x: PI / 2 - atan(D(x) / (1 - D(x) * D(x)).sqrt()), lambda r: r.uniform(-0.999, 0.999)),
    "atan": (atan, lambda r: r.uniform(-100, 100)),
    "exp": (lambda x: D(x).exp(), lambda r: r.uniform(-700, 700)),
    "expm1": (lambda x: D(x).exp() - 1, lambda r: r.uniform(-3, 3)),
    "log": (ln, lambda r: 10 ** r.uniform(-300, 300)),
    "log2": (lambda x: ln(x) / D(2).ln(), lambda r: 10 ** r.uniform(-300, 300)),
    "log10": (lambda x: D(x).log10(), lambda r: 10 ** r.uniform(-300, 300)),
    "log1p": (lambda x: (1 + D(x)).ln(), lambda r: r.uniform(-0.99, 10)),
    "sinh": (lambda x: (D(x).exp() - (-D(x)).exp()) / 2, lambda r: r.uniform(-700, 700)),
    "cosh": (lambda x: (D(x).exp() + (-D(x)).exp()) / 2, lambda r: r.uniform(-700, 700)),
    "tanh": (lambda x: ((2 * D(x)).exp() - 1) / ((2 * D(x)).exp() + 1), lambda r: r.uniform(-20, 20)),
    "asinh": (lambda x: (D(x) + (D(x) * D(x) + 1).sqrt()).ln() if x > 0 else -(-D(x) + (D(x) * D(x) + 1).sqrt()).ln(),
              lambda r: r.uniform(-1e6, 1e6)),
    "acosh": (lambda x: (D(x) + (D(x) * D(x) - 1).sqrt()).ln(), lambda r: r.uniform(1, 1e6)),
    "atanh": (lambda x: ((1 + D(x)) / (1 - D(x))).ln() / 2, lambda r: r.uniform(-0.999, 0.999)),
    "cbrt": (lambda x: (ln(abs(x)) / 3).exp() * (1 if x > 0 else -1), lambda r: r.uniform(-1e9, 1e9)),
    "sqrt": (lambda x: D(x).sqrt(), lambda r: 10 ** r.uniform(-300, 300)),
}
BINARY = {
    "pow": (lambda x, y: (D(y) * ln(x)).exp(), lambda r: (r.uniform(0.01, 100), r.uniform(-60, 60))),
    "atan2": (atan2, lambda r: (r.uniform(-100, 100), r.uniform(-100, 100))),
    "hypot": (lambda x, y: (D(x) * D(x) + D(y) * D(y)).sqrt(), lambda r: (r.uniform(-1e5, 1e5), r.uniform(-1e5, 1e5))),
}
# Results that must be exact (input expression, expected)
EXACT = [(f"Math.cbrt({k ** 3})", k) for k in range(1, 300)] + \
        [(f"Math.pow({b}, {e})", b ** e) for b in (2, 3, 7, 10) for e in range(0, 15)] + \
        [(f"Math.sqrt({k * k})", k) for k in range(1, 300)] + \
        [("Math.exp(0)", 1), ("Math.log(1)", 0), ("Math.cos(0)", 1), ("Math.log2(1024)", 10), ("Math.log10(1000)", 3),
         ("Math.hypot(3, 4)", 5), ("Math.atan2(1, 1) * 4", float(PI))]


def ulps(a, b):
    if a == b:
        return 0
    ia, ib = (struct.unpack("<q", struct.pack("<d", v))[0] for v in (a, b))
    ia = ia if ia >= 0 else -(ia & 0x7fffffffffffffff)
    ib = ib if ib >= 0 else -(ib & 0x7fffffffffffffff)
    return abs(ia - ib)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", type=Path, default=Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache"))
                    / "kos-test262" / "build")
    args = ap.parse_args()
    exe = js_test262.build_runner(args.build)
    rand = random.Random(162)
    jobs, checks = [], []
    for name, (ref, gen) in REFERENCE.items():
        xs = [gen(rand) for _ in range(600)]
        jobs.append(f"print([{','.join(map(repr, xs))}].map(v => Math.{name}(v)).join(','))")
        checks.append((name, xs, lambda x, ref=ref: ref(x)))
    for name, (ref, gen) in BINARY.items():
        xs = [gen(rand) for _ in range(600)]
        jobs.append(f"print([{','.join('[%r,%r]' % p for p in xs)}].map(p => Math.{name}(p[0], p[1])).join(','))")
        checks.append((name, xs, lambda p, ref=ref: ref(*p)))
    jobs.append(f"print([{','.join(e for e, _ in EXACT)}].join(','))")
    data = b"".join(b"0 %d\n" % len(j.encode()) + j.encode() for j in jobs)
    out = subprocess.run([str(exe), "65536", "1024", "60000"], input=data, capture_output=True, check=True)
    lines = [ln_[6:] for ln_ in out.stdout.decode().splitlines() if ln_.startswith("PRINT ")]
    assert len(lines) == len(jobs), out.stdout.decode()[-500:]
    failures = []
    for (name, xs, ref), line in zip(checks, lines):
        worst = (0, None)
        for x, got in zip(xs, map(float, line.split(","))):
            want = float(ref(x))
            u = ulps(got, want)
            if u > worst[0]:
                worst = (u, x)
        status = "ok" if worst[0] <= 1 else "FAIL"
        print(f"  {name:6} {status}: at most {worst[0]} ulp")
        if worst[0] > 1:
            failures.append(f"{name}({worst[1]!r}): {worst[0]} ulp")
    for (expr, want), got in zip(EXACT, map(float, lines[-1].split(","))):
        if got != float(want):
            failures.append(f"{expr} = {got!r}, not {want!r}")
    for f in failures:
        print("FAIL", f)
    print(f"JavaScript Math accuracy: {'PASS' if not failures else 'FAIL'} "
          f"({len(checks)} functions within 1 ulp, {len(EXACT)} exact results)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
