# KOs Browser 0.1: first release and compatibility (#174)

KOs Browser 0.1 is for reading. It opens public web pages over HTTPS, shows
their text, links, forms, style sheets and scripts, and says clearly what it
cannot show. It is not compatible with complex web applications, and this
release does not promise that it will be. This page lists what was tested,
what is implemented, the measured budgets and limits, and how the browser
and its dependencies are kept up to date.

Design and decisions: [ADR](browser-architecture.md) (#152). Tracker: #151.

## Install and open

A clean install from a seed disk built by this tree has everything:

| What | Where |
| --- | --- |
| The browser, verified at every start | `/bin/browser.uelf` on the seed disk ([installed executable](browser-offline.md#installed-executable-411)) |
| Its desktop entry | `/usr/share/desktop/browser.desktop`: **A → KOs Browser** |
| The renderer, one isolated process per page | embedded in the kernel ([renderer IPC](browser-renderer-ipc.md)) |
| Mozilla's root store (KCA2) and Mbed TLS | inside `/bin/browser.uelf`, pinned by SHA-256 ([trust](browser-trust.md)) |
| Built-in help | `kos:/guide`, `kos:/about`, `kos:/javascript`, and `browser --help` |

The build never writes to an existing persistent disk. A disk made before
this release keeps its old browser until it is installed from a new seed.

Open it with **A → KOs Browser**, or type `browser` in a graphical
terminal. HTTPS needs a trusted entropy source on the boot line:
`entropy=rdseed` on a physical machine with RDSEED, or `entropy=rdseed-vm`
in a VM you trust. CMake adds the second with `-DKOS_TRUSTED_VM_ENTROPY=ON`
([entropy](browser-entropy.md)). Without it, `https://` addresses report
"HTTPS unavailable: no trusted entropy source", and the built-in pages and
typed `http://` addresses still work.

## What was tested

Each release check runs on a fresh copy of the seed disk, with no network
or only a local fixture, in CI:

| Check | What it proves | Where |
| --- | --- | --- |
| `browser_mvp_test.py` | Seed has the verified executable and its menu entry. The menu opens the browser. A page is drawn with its own `<style>` sheet. Clicking a link opens the next page. A PDF and a gzip-compressed page give readable errors. The isolated JavaScript demo runs. | `web-renderer.yml`, lab image (`KOS_WEB_FETCH_LAB`) |
| `browser_offline_test.py` | Built-in pages, keyboard and mouse, history, reload, cancel, address policy, a killed renderer, the JavaScript limits, at 1 and 4 vCPUs | `ring3.yml` |
| `browser_fetch_test.py` | A page's own scripts and same-origin `fetch()`, other origins refused, abort, cancel on leaving | `web-renderer.yml`, lab image |
| `browser_budget_test.py` | The budgets below, 19 documents per run | `web-renderer.yml` |
| `web_host_suite.py` | URL, HTTP, DOM, CSS, page style sheets, layout, media, script finder, egress policy, and a corpus with deterministic mutations, under ASan and UBSan | `web-renderer.yml`, no network |
| `browser_https_test.py` | A secure page verified against Mozilla's roots, the same page over `http://`, an expired certificate and a TLS 1.2-only server refused, private addresses and other ports blocked | `web-smoke.yml`, weekly, Internet |

### Sites

`tools/browser_sites_survey.py` opens public sites and reads the status
line and title off the screen. Sites change, so this is a record of one
day, not a test. Run on 2026-12-27, 2 vCPUs, TCG, `entropy=rdseed-vm`:

<!-- sites:begin -->
| Address | Status line | Title |
| --- | --- | --- |
| www.example.org | Secure, time not verified \| www.example.org \| TLSv1.3 TLS1-3-CHACHA20-POLY1305-SHA256 \| 1 script ran | Example Domain |
| info.cern.ch | Not secure: the certificate has expired |  |
| www.gnu.org | Secure, time not verified \| www.gnu.org \| TLSv1.3 TLS1-3-AES-256-GCM-SHA384 | The GNU Operating System and the Free Software Movement |
| text.npr.org | Secure, time not verified \| text.npr.org \| HTTP 403 | Access Denied |
| lite.cnn.com | Secure, time not verified \| lite.cnn.com \| TLSv1.3 TLS1-3-CHACHA20-POLY1305-SHA256 \| 2 scripts ran | Breaking News, Latest News and Videos \| CNN |
| www.kernel.org | Secure, time not verified \| www.kernel.org \| TLSv1.3 TLS1-3-CHACHA20-POLY1305-SHA256 | The Linux Kernel Archives |
| www.debian.org | Secure, time not verified \| www.debian.org \| TLSv1.3 TLS1-3-CHACHA20-POLY1305-SHA256 | Debian -- The Universal Operating System |
| news.ycombinator.com | Secure, time not verified \| news.ycombinator.com \| TLSv1.3 TLS1-3-AES-256-GCM-SHA384 \| 1 script ran | Hacker News |
| lobste.rs | Secure, time not verified \| lobste.rs \| TLSv1.3 TLS1-3-CHACHA20-POLY1305-SHA256 \| 1 script not run | Lobsters |
| html.duckduckgo.com/html | Secure, time not verified \| html.duckduckgo.com \| HTTP 202 | DuckDuckGo HTML: Private Search Without JavaScript |
| en.wikipedia.org/wiki/Intel_80386 | Scripts stopped: they ran past the page's 2 seconds | i386 - Wikipedia |
| developer.mozilla.org | Scripts stopped: they ran past the page's 2 seconds | MDN Web Docs |
| github.com | The server did not answer in time |  |
| www.google.com | Secure, time not verified \| www.google.com \| TLSv1.3 TLS1-3-CHACHA20-POLY1305-SHA256 \| 10 scripts ran | Google |
| expired.badssl.com | Secure connection refused by the server: most likely it does not offer TLS 1.3 |  |
| wrong.host.badssl.com | Secure connection refused by the server: most likely it does not offer TLS 1.3 |  |
| self-signed.badssl.com | Secure connection refused by the server: most likely it does not offer TLS 1.3 |  |
| untrusted-root.badssl.com | Secure connection refused by the server: most likely it does not offer TLS 1.3 |  |
| tls-v1-2.badssl.com | Secure connection refused by the server: most likely it does not offer TLS 1.3 |  |
| http://neverssl.com/ | Script error: ReferenceError: 'c' is not defined (script 1, line 3) | NeverSSL ? You're online |
<!-- sites:end -->

What the run shows:

- Pages without heavy layout read well, with their links: example.org,
  GNU, CNN lite, kernel.org, Debian, Hacker News, Lobsters, DuckDuckGo
  HTML, Google. A page whose layout comes from a linked sheet or tables
  (Hacker News) reads as text in document order.
- Wikipedia and MDN are drawn, but their scripts pass the 2 s budget on
  TCG and are stopped; the page stays readable.
- GitHub (530 KiB of HTML) does not arrive within the 30 s request
  budget on TCG.
- The status line names each failure: an expired certificate
  (info.cern.ch), a server without TLS 1.3 (all of badssl.com's test
  hosts now answer only TLS 1.2, so its certificate cases are covered by
  `browser_https_test.py` and the corpus instead), an HTTP error (403 from
  text.npr.org), a script error (neverssl.com uses its `<canvas>` by its
  ID as a global, which the DOM does not provide).
- Before this run, the browser refused Wikipedia, MDN, GitHub and
  DuckDuckGo: they send 2 to 5 KiB of Content-Security-Policy in one
  header line. Header fields the client does not read may now run past
  the 1,200-byte line bound, unread ([HTTP](browser-http.md)).

## What is implemented

| Area | Supported | Not supported |
| --- | --- | --- |
| Network | HTTPS with TLS 1.3 only, verified against Mozilla's roots and their restrictions. `http://` only when typed, marked Not secure. GET, up to 5 redirects. HTTP/1.1 with Content-Length, chunked or close-delimited bodies ([HTTP](browser-http.md), [HTTPS](browser-https.md)) | TLS 1.2 and older, HTTP/2 and HTTP/3, compression, chunk extensions, IPv6, IDNs, proxies, POST, cookies, cache |
| Addresses | `https://`, `http://` (typed), `kos:/` built-in pages, relative links ([URL policy](browser-url-policy.md)) | `file:`, `data:`, `javascript:`, links from HTTPS to HTTP, private and loopback addresses, ports other than 80 and 443 |
| Documents | `text/html` (UTF-8, Latin-1, invalid UTF-8 decoded), `application/xhtml+xml` read as HTML, `text/plain`. Up to 256 KiB, 4,096 nodes and 65,000 bytes of text: past that the page is cut and the status line says so | PDF, images or anything else as a document: "Cannot show … content" |
| HTML | Headings, paragraphs, lists, links, `pre`, `code`, sections and other blocks, inline text, `br`, forms (`form`, `input`, `button`, `label`) drawn and edited, never sent ([DOM](browser-dom.md)) | Tables as tables, `iframe`, `canvas`, `video`, `audio`, `svg`, templates |
| CSS | The page's `<style>` sheets (screen and all media), inline `style`, the browser's sheet. Type, class, ID, compound, descendant selectors and selector lists. `color`, `background-color`, `font-size` (px), `font-weight`, `font-family` (generic), `margin`, `padding`, `border-width` (one value), `border-color`, `display: none` ([CSS](browser-css.md), [layout](browser-layout.md)) | Linked sheets, `@media` rules, pseudo-classes, attribute selectors, child and sibling combinators, units other than px, shorthands with several values, `position`, floats, flex, grid, web fonts |
| Images | The built-in pages' PNG and JPEG ([media](browser-media.md)) | Images from the web: their `alt` text is shown |
| JavaScript | ECMAScript as QuickJS 2026-06-04 implements it. Classic scripts, inline and same-origin external. DOM, events, timers, microtasks, same-origin `fetch()` ([JavaScript](browser-js.md), [fetch](browser-fetch.md)) | Modules, workers, storage, cookies, WebSockets, `XMLHttpRequest`, other-origin requests |
| Text | Latin-1 and the euro sign in the 8×8 font | Other scripts (a box is drawn), bidirectional text, shaping |

## Budgets, measured

ADR budgets, measured by `browser_budget_test.py` on QEMU TCG, 256 MiB, with
the built-in pages (#173, [maintenance](browser-maintenance.md#budgets-measured)):

| Budget | Target | 1 vCPU | 2 vCPUs | 4 vCPUs |
| --- | --- | --- | --- | --- |
| Memory of one tab (renderer + browser + channel) | ≤ 32 MiB | 28.8 MiB | 28.8 MiB | 28.8 MiB |
| Renderer, within its private window | ≤ 16 MiB | 14.4 MiB | 14.4 MiB | 14.4 MiB |
| CPU of a static page once painted | ≤ 5 % of a vCPU | 0.3 % | 0.4 % | 0.5 % |
| Stop on cancel, close or navigation (p95) | ≤ 100 ms | 0 ms | 0 ms | 0 ms |
| First frame (p95, not a budget of a page from the network) | ≤ 2 s | 380 ms | 240 ms | 330 ms |
| Script past 2 s or 6 MiB | stops cleanly | yes | yes | yes |

Both programs are larger than the ADR's first target of 256 KiB per
executable. The browser is 441 KiB, with TLS, X.509 and the root store. The
renderer is 945 KiB, with QuickJS, and is embedded in the kernel. The
protected loader takes up to 2 MiB.

## Limits and recovery

| What happens | What the user sees | What still works |
| --- | --- | --- |
| A page larger than the budgets | The page, cut, and "… \| page cut short" | Everything |
| A response larger than 1 MiB, or with more than 32 KiB of headers | "The page is larger than 1 MiB", "The server's answer has more headers than this browser reads" | Everything |
| A page or response the browser cannot read | "Cannot show … content", "The server answered in a form this browser does not read" | Everything |
| A certificate that does not verify, or no TLS 1.3 | "Not secure: …" or "Secure connection refused …", and no page | Everything |
| A script past its time or memory | "Scripts stopped: …"; the page stays as drawn | Links, scrolling, the next page |
| A script error | "Script error: …" with script and line | The page's other scripts |
| The renderer killed or crashed | "The page stopped: its renderer ended (F5 reloads it)" | Everything |
| A server that does not answer | "The server did not answer in time"; Esc stops at once | Everything |
| Closing the window | The renderer stops with the browser, 0 ms | A new browser starts at `kos:/home` |

## Later decisions

These are not in 0.1. Each one needs its own issue, with a design, its
budgets and tests, before it is built:

- **Layout: flex and grid.** Many sites lay out their pages with them. A
  page that uses them reads today as blocks in document order, which is
  usually legible. Implementing them needs a box model with intrinsic
  sizes, which the current flow layout does not have. Decide between
  extending `web_layout.c` and porting a maintained engine after
  measuring code size and memory in the renderer's 16 MiB window.
- **Linked style sheets and `@media`.** Fetch `<link rel=stylesheet>` from
  the page's own origin through the existing FETCH path, with the same
  byte and rule budgets. Evaluate `@media` for the window's width.
- **Images from the web.** The PNG and JPEG decoders are bounded for
  built-in images only. Before fetching images, review them for untrusted
  input and fuzz them in the corpus.
- **Cookies and sessions.** None today, so nothing is tracked and no login
  works. Any cookie store needs a per-site policy, a way to clear it, and
  a decision about storing it on disk. Forms that send data over the
  network come with it.
- **Protocols.** HTTP/2, compression (gzip or brotli) and IPv6 each need
  a maintained, bounded implementation. TLS 1.2 stays off: falling back to
  it would weaken every connection.
- **IDNs.** Punycode needs a reviewed IDNA mapping and a display policy
  against look-alike names.

## Updates

Dependencies (Mbed TLS, QuickJS, lwIP, Mozilla's roots, IANA's RDAP list)
are pinned in `kernel/vendor/web-dependencies.json`. `web_deps_check.py`
verifies them without a network in every CI run. The weekly smoke reports
reviews that are due. To update a library or the root store, follow
[browser maintenance](browser-maintenance.md#updating-a-library): every
update runs the host suite, the corpus, the budgets and the QEMU tests
again, and changes this page if what is supported changes.

A browser built from this tree is updated by building a new seed and
installing from it. A security fix in TLS, X.509 or the root store is a
reason to publish a new seed at once.
