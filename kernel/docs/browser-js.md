# JavaScript in KOs Browser (#162)

KOs Browser runs ECMAScript with [QuickJS](https://bellard.org/quickjs/)
2026-06-04: an interpreter, with no JIT. It runs inside the page's
[isolated renderer](browser-renderer-ipc.md), one engine per document. The
renderer has no files, network, window or console, and a page's scripts get
less: the language only. There is no `window`, `document`, `console`,
timers, `fetch`, storage or modules. QuickJS's OS library (`quickjs-libc`:
files, processes, timers, workers) is not built.

The page APIs (#167) and scripts for web pages (#172) come later. For now
only the bundled `kos:/` pages run their scripts. A web page's scripts are
counted on the status line ("3 scripts not run"), never run.

## What a page's scripts get

| | |
| --- | --- |
| Language | ECMAScript as QuickJS implements it: classes, private fields, generators, async functions and promises, destructuring, BigInt, Proxy, Reflect, typed arrays, `Map`/`Set`/`WeakRef`, RegExp with Unicode properties, JSON, `Date` (UTC) |
| Scripts | inline classic `<script>` elements (no `type`, or a JavaScript MIME type), in document order, after the page's first frame. `src=` scripts are not fetched and `type=module` ones are not run. Both are counted as not run. At most 64 per page. |
| Time | 2 seconds for all of a page's scripts, measured on the renderer's clock. The engine checks it every few thousand bytecodes and inside regular expressions. |
| Memory | a 6 MiB heap and a 1 MiB stack, in the renderer's own address space. A script can nest about 2,700 calls before `InternalError: stack overflow`, which it can catch. |
| Clock | `Date` gets the browser's time when the page loaded (trusted UTC, else the RTC, else the epoch), moving with the renderer's clock. Time zone: UTC. |
| Threads | none. `Atomics.wait` throws, as on a browser's main thread. |

A script that throws is reported, and the page's next scripts still run. A
script past the time or the heap stops, and with it the page's other
scripts. The page stays as drawn either way. Leaving the page (a link, Back,
F5 or a new address) makes the kernel stop its renderer: a running script
ends with it, whatever it was doing.

The status line tells how they ended:

| Status line | |
| --- | --- |
| `… \| running 2 scripts` | they run (the page already shows) |
| `… \| 2 scripts ran` | all ran to their end |
| `Script error: TypeError: not a function (script 1, line 2)` | one threw: the first error, with its script and line |
| `Scripts stopped: they ran past the page's 2 seconds` | |
| `Scripts stopped: they used up the page's memory` | |
| `… \| 3 scripts not run` | a web page, or external/module scripts |

**kos:/javascript** checks the language when it opens (status `1 script ran`).
It links to three demos: a script that never ends, one that fills its
memory, and one that throws.

## How it is built

| File | |
| --- | --- |
| [vendor/quickjs](../vendor/quickjs/UPSTREAM.md) | the release archive, unmodified, pinned by SHA-256 |
| [tools/kos_js_lib.py](../../tools/kos_js_lib.py) | checks and unpacks it, and compiles the engine's core (`quickjs.c`, `libregexp.c`, `libunicode.c`, `cutils.c`, `dtoa.c`) with KOs's C library into `libkosjs.a`: freestanding i386, no libgcc, nothing downloaded |
| [user/js_libc](../user/js_libc) | the C headers QuickJS includes: only what KOs defines |
| [user/js_runtime.c](../user/js_runtime.c) | malloc on the page's heap (boundary tags, size classes), a complete `snprintf`, `Date`'s clock, and the single-threaded atomics gcc calls for `-march=i386` |
| [user/js_math.c](../user/js_math.c) | libm on the x87 FPU |
| [user/js_page.c](../user/js_page.c) | one page's engine: limits, the interrupt, the private stack, error messages |
| [user/webrender_js.c](../user/webrender_js.c) | finds the page's scripts and runs them |

ECMAScript requires double-precision arithmetic, and the x87 FPU computes in
extended precision. Scripts therefore run with the FPU rounding to double.
js_math.c raises the precision inside its own functions and uses the FPU's
`f2xm1`, `fyl2x`, `fpatan`, `fsin` and `fscale` with about 11 spare bits, then
rounds once. `sin`, `cos` and `tan` reduce their argument themselves with a
three-piece π/2 (Cody–Waite) below 2^30: the FPU's own 66-bit π costs up to
10 ulp near its multiples. Rounding, `fmod` and `sqrt` are exact.

The renderer's image grows to about 820 KB of code, and the page's heap and
stack take 7 MiB of its address space. Together with its frame and layout
buffers that is 14.6 MB, inside the 16 MiB user window.

## Tests

- `tools/js_test262.py`: Test262 at the revision QuickJS 2026-06-04 was
  tested against (downloaded once, checked against its SHA-256). It runs the
  engine as the renderer links it, in a static i386 Linux program with no C
  library (`tools/tests/js_test262_host.c`), with the page's 6 MiB heap and
  1 MiB stack.
  - Declared subset: the scripts of `test/built-ins`, `test/language` and
    `test/annexB`, in sloppy and in strict mode.
  - Left out: modules and `import()`, Intl, staging, multi-agent tests,
    and the features QuickJS does not implement.
  - Test262's `regExpUtils.js` builds arrays of every code point. Its
    Unicode property and class-escape tests run with a 64 MiB heap.
  - Result: 78,795 of 78,816 runs pass. The 21 failures are QuickJS's own,
    listed in its `test262_errors.txt` and in
    [js_test262_known.txt](../../tools/js_test262_known.txt).
- `tools/js_math_test.py`: every Math function on random arguments against a
  60-digit reference, within 1 ulp; 665 results that must be exact (cubes,
  powers, square roots).
- `tools/tests/webrender_js_scan_test.c` (host): which `<script>` elements run.
- `ring3-browser-offline-test` (QEMU, 1 and 4 vCPU): one boot opens the
  JavaScript pages.
  - kos:/javascript reports `1 script ran`.
  - The loop and the memory bomb stop at their limits while the page stays.
  - Back during a running script stops its renderer: the script never
    reports.
  - The thrown error is shown with its line.
  - The terminal still answers.

To run them from the repository:

    python3 tools/js_test262.py
    python3 tools/js_math_test.py
