# QuickJS release archive

Source: https://bellard.org/quickjs/ (release 2026-06-04)
File: quickjs-2026-06-04.tar.xz
SHA-256: b376e839b322978313d929fd20663b11ba58b75df5a46c126dd19ea2fa70ad2a
(computed on download; the site publishes no checksum)
License: MIT (LICENSE), copyright Fabrice Bellard and Charlie Gordon.

The archive is unmodified. `tools/kos_js_lib.py` checks its SHA-256, unpacks
it into the build tree and compiles the engine's core freestanding with KOs's
own C library (kernel/user/js_libc, js_runtime.c, js_math.c) for KOs
Browser's renderer (kernel/docs/browser-js.md). `quickjs-libc.c`, `qjs.c`,
`qjsc.c` and `run-test262.c` are not built. Nothing is downloaded during a build.

Maintenance: QuickJS has a release every few months. To upgrade, download a
reviewed release, replace the archive, and update VERSION and SHA256 in
tools/kos_js_lib.py and the archive name in kernel/cmake/CMakeLists.txt and
tools/js_test262.py. Then update TEST262_COMMIT (QuickJS's Makefile names it)
and TEST262_SHA256, compare tools/js_test262_known.txt with the release's
test262_errors.txt, and rerun tools/js_test262.py, tools/js_math_test.py and
ring3-browser-offline-test.
