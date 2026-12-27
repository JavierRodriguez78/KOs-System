# KOs Browser: regressions, budgets and dependency upkeep (#173)

KOs Browser's tests run in CI without the Internet. The few checks that need
public sites run on their own, by hand or once a week, and never block a
pull request. This page lists what runs where, how the resource budgets of
the [architecture](browser-architecture.md) are measured, and how to update
the vendored libraries and the root store.

## What runs where

| Suite | Where | Network | What it covers |
| --- | --- | --- | --- |
| `tools/web_host_suite.py` | host, ASan + UBSan | none | URL, HTTP/1.1, DOM, CSS, page style sheets, layout, media, the renderer's script finder and policy, egress rules, the corpus |
| `tools/tests/web_corpus_test.c` (in the suite) | host | none | the corpus and its deterministic mutants (below) |
| `tools/web_deps_check.py` | host | none | the dependency inventory (below) |
| `tools/js_dom_test.py`, `js_math_test.py`, `js_test262.py` | host, i386 static | Test262 archive, cached and pinned | QuickJS as the renderer builds it ([browser-js.md](browser-js.md)) |
| `tools/web_tls_host_test.py`, `web_ca_test.py` | host | pinned archives, cached | TLS 1.3 and X.509 against a local server and its own CA ([browser-tls.md](browser-tls.md), [browser-trust.md](browser-trust.md)) |
| `tools/web_http_qemu_test.py`, `web_tls_qemu_test.py` | QEMU, `unshare --net` | QEMU's own, local servers | HTTP and TLS in Ring 3, with servers and a CA separate from the guest |
| `tools/browser_offline_test.py` | QEMU | none | the browser's interface, built-in pages, script budgets (`BrowserScripts`), DOM (`BrowserDom`) |
| `tools/browser_renderer_test.py` | QEMU, lab build | none | the isolated renderer's denials |
| `tools/browser_fetch_test.py` | QEMU, lab build | two local origins | page scripts and same-origin fetch ([browser-fetch.md](browser-fetch.md)) |
| `tools/browser_mvp_test.py` | QEMU, lab build | one local origin | the release check on a clean seed ([browser-mvp.md](browser-mvp.md)) |
| `tools/browser_budget_test.py` | QEMU | none | memory, CPU and latency budgets (below) |
| `tools/browser_https_test.py` | QEMU | **public Internet** | smoke test against real sites: `web-smoke.yml` only |
| `tools/browser_sites_survey.py` | QEMU | **public Internet** | how real sites read, for the compatibility matrix: by hand only |

The workflows: `web-http.yml`, `web-tls.yml` and `web-renderer.yml` (called
by `ring3.yml` on pull requests) run everything above except the smoke
test. `web-smoke.yml` runs `browser_https_test.py` and the dependency
review report by hand (`workflow_dispatch`) and every Monday. Public sites
change, so a red smoke run is a lead to follow up, not a regression in itself.

## The corpus

`tools/tests/web_corpus/` holds small documents written for KOs, with the
structure of simple sites (a domain placeholder page, an article, a form,
tag soup), style sheets, `urls.txt` and raw HTTP responses. No file was
copied from a website. The name says what must happen:

- `ok-*`: must parse, style, lay out and paint, or load;
- `bad-*`: must fail with an error result (`bad-utf8.html`, two lengths,
  chunk extensions, `Content-Encoding`, ...);
- `limit-*`: must fail with the module's `LIMIT` result.

`urls.txt` has one `ok URL` or `bad URL` per line. A URL is `ok` when it
parses against `https://example.org/dir/page?q=1#f` and the browser would
navigate to it. IDNs (`xn--`), user information, `javascript:`, `data:` and
`file:` are `bad`, by [policy](browser-url-policy.md).

The test then makes 300 mutants of each file (bit flips, deleted and
repeated spans, inserted tokens such as `<div>`, `&#`, `{`, `\r\n`, `0\r\n`,
truncation) from a seed (0x173 by default). It also builds one case past
each documented limit: input, nodes, text, depth, CSS bytes and rules, URL
length, header block, body capacity, a server that never answers (timeout)
and a cancelled load. Every case must:

- end with a declared result;
- leave no partial output: a failed parse keeps no nodes, a failed cascade
  no styles, a failed response no body, a failed URL parse leaves its
  output untouched;
- keep the tree's invariants (parents before children, string offsets
  inside the arena, depth under the cap) and the layout's bounds;
- finish within 2 s on the sanitized host build (the slowest case takes
  about 0.2 s).

Try more seeds when you change a parser:

    python3 tools/web_host_suite.py --only corpus --build /tmp/web
    /tmp/web/web-corpus tools/tests/web_corpus 5000 0x1234

Add a file when a page breaks the engine. Reduce it to the few lines that
matter, name it for the result you expect, and note the issue in the commit.

## Budgets, measured

The kernel's renderer channel logs one line per document when its renderer
stops, either because the browser moved to another document or because the
browser ended:

    web: metrics document 12: first frame 180 ms, renderer 9312 KiB, browser 2044 KiB,
         channel 4128 KiB, cpu 160 ms, after first frame 0 of 5510 ms, stop 10 ms (launcher 0 ms)

- **first frame**: from the browser's `KOS_SC_WEB_IPC_OPEN` to the
  renderer's first frame. That covers starting the process, parsing,
  styling, layout and painting.
- **renderer / browser**: pages mapped in each process's private program
  window, in KiB. For the renderer, the largest figure seen at its frames
  and at its stop. The browser shows 0 once it has ended.
- **channel**: the kernel's buffers for the channel: two message queues and
  the frame, at the largest frame size.
- **cpu**: the renderer's CPU time. **after first frame A of W**: CPU time
  used after the first frame, out of the wall time the page stayed up.
- **stop**: from the browser leaving the document (its next `OPEN`, or the
  browser's end) to the moment the renderer could run no more. The
  scheduler notes that moment in the renderer's record
  (`Scheduler::NoteEndLocked`). It is 0 when the renderer ended by itself
  before, as one whose calls fail with `E_CANCELLED` may. The renderer's
  CPU time then comes from that record. **launcher**: how long the
  launcher took to get to the document after the browser left it. It
  delays the next renderer's start, and so the next first frame, not the
  stop.

Times come from the 100 Hz PIT, so each figure is good to 10 ms.
`tools/browser_budget_test.py` visits the built-in pages several times
(`--rounds`, default 3) and keeps each static page up for 5 s. Then it runs
`kos:/javascript-loop` and `kos:/javascript-memory`, leaves a page whose
script still runs, and closes the browser. Budgets
([architecture](browser-architecture.md#presupuestos-iniciales-y-medición)):

| Budget | Checked as |
| --- | --- |
| ≤ 32 MiB for one tab | renderer + browser + channel, for every document |
| JS heap within the renderer's 16 MiB window | renderer ≤ 16 MiB |
| ≤ 5 % of a vCPU once a static page painted | `after first frame` / `of`, for static pages up 5 s or more |
| p95 ≤ 100 ms to cancel or close | `stop` of the page left while its script runs, and of the closed browser; the same bound for every other page left |
| script budgets stop cleanly | the page shows its "Scripts stopped" status, and the browser and the next page keep working |

The renderer stops in the browser's own `OPEN` call, or as the browser
ends, so `stop` is 0 ms on 2 vCPUs under TCG. Before that change the
launcher stopped it, and about one document in six took 100 ms or more.
The launcher thread, the browser and its renderers all run on CPU 0. The
desktop's main loop (`kernel-main`) runs there too, at critical priority,
and while pages load and paint one of its frames can take 90 to 230 ms.
No thread on CPU 0 runs during such a frame, whatever its priority. The
`launcher` figure still shows those waits. They delay the next page's
first frame.

The test writes every document's figures and the summary to
`$KOS_CI_EVIDENCE_DIR/browser-budget.json`: p50 and p95 of the first frame,
of stopping on navigation and of the launcher's delay, and the cancel and
close samples.
`KOS_QEMU_CPUS` sets the number of vCPUs (2 by default). The ADR asks for 1
and 4.
CI keeps that file with the run's evidence. To compare a change, run the
test before and after it on the same host. TCG timing varies with the
host's load, so first-frame times are reported and not judged.

## Dependency inventory

`kernel/vendor/web-dependencies.json` lists every directory of
`kernel/vendor` and the test-only downloads. For each it records the
version, upstream, where advisories are published, the licence and the
licence file's SHA-256, the SHA-256 of each vendored file (or of the whole
lwIP tree), local changes, the build tools that pin the same digest, its
tests and the date of the last review. `tools/web_deps_check.py` checks all
of it offline in CI, and fails when:

- a vendored file or licence differs from its recorded digest;
- a pin (for example `SHA256` in `tools/kos_tls_lib.py`, the archive name in
  `kernel/cmake/CMakeLists.txt`) no longer names the inventory's digest or
  archive;
- `UPSTREAM.md` does not name the digest;
- a new directory appears in `kernel/vendor` without an entry;
- the table below is out of date.

<!-- web-dependencies:begin -->
| Component | Version | Licence | Used for | Reviewed |
|---|---|---|---|---|
| [mbedtls](https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-4.1.2) | 4.1.2 | Apache-2.0 OR GPL-2.0-or-later (used under Apache-2.0) | TLS 1.3 client and X.509 for KOs Browser and ipinfo | 2026-12-27 |
| [quickjs](https://bellard.org/quickjs/) | 2026-06-04 | MIT | JavaScript VM (no JIT) in KOs Browser's renderer | 2026-12-27 |
| [lwip](https://github.com/lwip-tcpip/lwip/tree/77dcd25a72509eb83f72b033d219b1d40cd8eb95) | 2.2.1 (STABLE-2_2_1_RELEASE, 77dcd25a72509eb83f72b033d219b1d40cd8eb95) | BSD-3-Clause | TCP/IP stack under the browser's sockets | 2026-12-27 |
| [mozilla-nss-roots](https://hg-edge.mozilla.org/projects/nss/raw-file/019b24a872d10bb0cb7b0a7fd38b1b76b31390fc/lib/ckfw/builtins/certdata.txt) | NSS builtins 2.96, revision 019b24a872d10bb0cb7b0a7fd38b1b76b31390fc | MPL-2.0 | Root store (KCA2) with Mozilla's distrust dates and name constraints | 2026-12-27 |
| [iana-rdap](https://data.iana.org/rdap/) | dns.json 2026-12-02T20:00:03Z, ipv4.json 2019-06-07T19:00:02Z | IANA registry data, public | RDAP bootstrap registry for ipinfo (not the browser) | 2026-12-27 |

Test-only inputs (downloaded and checked against their SHA-256; never in the image):

| Input | Version | Licence | Used for |
|---|---|---|---|
| [test262](https://codeload.github.com/tc39/test262/tar.gz/5c8206929d81b2d3d727ca6aac56c18358c8d790) | 5c8206929d81b2d3d727ca6aac56c18358c8d790 | BSD-3-Clause | ECMAScript conformance suite at the revision QuickJS 2026-06-04 was tested against (host only, cached) |
| [curl-cacert](https://curl.se/ca/cacert-2026-12-03.pem) | 2026-12-03 | MPL-2.0 | Mozilla roots as PEM (KCA1) for the TLS laboratory only; the browser uses KCA2 |
<!-- web-dependencies:end -->

### Reviews

Check each component's advisories at least once a month
(`review_days`: 31), and whenever an advisory comes out for one of them.
`python3 tools/web_deps_check.py --due` lists the reviews that are due. The
weekly smoke workflow prints the same list. A due review never fails a
build: the review happens in a pull request that updates `reviewed`.

### Updating a library

1. Download the release from the upstream in the inventory, over HTTPS, and
   read its changelog and advisories.
2. Replace the file in `kernel/vendor/<name>/` (for lwIP, the same subset of
   files, then carry the local change in `src/core/mem.c` across). Never
   patch an archive: KOs's changes live in its own sources.
3. Update the digest and version in the tool that pins it (the `pins`
   list), in `UPSTREAM.md` and in the inventory. For lwIP, record
   `python3 tools/web_deps_check.py --tree kernel/vendor/lwip/src`.
4. Follow the component's own notes in its `UPSTREAM.md` (for example,
   QuickJS's Test262 revision and known failures).
5. Run `tools/web_deps_check.py --write-doc`, then the component's `tests`
   from the inventory, `tools/web_host_suite.py` and
   `tools/browser_budget_test.py` before and after. A size or budget
   regression goes in the pull request's description.
6. If a component can no longer be maintained, leave the feature off rather
   than keep an unsupported version
   ([architecture](browser-architecture.md)).

### Updating the root store

The browser trusts KCA2, which `tools/mozilla_roots.py` builds from
Mozilla's `certdata.txt`. Follow "Mozilla's restrictions (KCA2)" in
[browser-trust.md](browser-trust.md): pin the new NSS revision and its
SHA-256, regenerate, review the roots that were added or removed and the
distrust dates, update the inventory and `UPSTREAM.md`, and run
`web_ca_test.py`, `web_tls_qemu_test.py ... trust` and the smoke workflow.
`curl-cacert` (KCA1) is used only by the TLS laboratory. It is updated in
`tools/web_ca_bundle.py`.
