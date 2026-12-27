# A web page's own scripts and fetches (#172)

Web pages run their scripts in their [isolated renderer](browser-renderer-ipc.md),
as the built-in pages do ([JavaScript](browser-js.md)). A page may load scripts
and data from its own origin, and from nowhere else: the same scheme, host
and port as the page. The renderer has no network. It asks the browser,
which holds the network, checks every request and fetches it.

## What a page may load

| | |
| --- | --- |
| Scripts | classic `<script>` elements, inline and external (`src=`), run in document order after the page's first frame. An external script is fetched when its turn comes; the ones after it wait for it. An external script of another origin, one that fails or answers other than 2xx is counted as not run, and the next ones still run. `type=module` is not run. At most 64 per page. |
| `fetch()` | GET only, no request body. It resolves with a `Response`: `ok`, `status`, `url`, `redirected`, `type` (`basic`), `headers.get('content-type')`, and the body as `text()`, `json()` or `arrayBuffer()` (the text as UTF-8). Another origin, a redirect that leaves the origin, a network failure or a body over 256 KiB rejects with a `TypeError`. |
| `AbortController` | `fetch(url, {signal})`: aborting rejects with `AbortError`, and the browser drops or closes that request. `AbortSignal.timeout(ms)` too. |
| Headers sent | the browser's own: `Host`, `User-Agent: KOs-Browser/0.1`, `Accept-Encoding: identity`, `Connection: close`. A script cannot add any. No cookies. |
| Not there | other methods (POST, PUT, ...), CORS, `XMLHttpRequest`, `WebSocket`, storage (`localStorage`, IndexedDB, cookies), service workers, workers, `import()`, native APIs. |

The bodies are text: UTF-8 (invalid bytes become U+FFFD), or Latin-1 when the
response says `charset=iso-8859-1`, `windows-1252`, `latin1` or `us-ascii`.

At most 16 of a page's fetches wait at once; the 17th rejects at once. The
browser runs one request at a time, in the order they were asked, and only
while no document loads.

## The origin rule

The browser resolves each address against the page's own (after its
redirects), then applies `web_url_check(WEB_URL_RESOURCE, ...)`
([URL policy](browser-url-policy.md)):

- the target must have the page's scheme, host and port: `https://a.example`
  cannot read `https://b.example`, nor `http://a.example`, nor
  `https://a.example:8443`;
- `kos:`, `file:`, `data:` and every other scheme are refused, and a built-in
  page fetches nothing;
- every redirect is checked again (`WEB_URL_RESOURCE_REDIRECT`): a redirect
  to another origin is refused, at most 5 redirects, never HTTPS to HTTP.

A refused request never reaches the network: the other server sees nothing.
An HTTPS page's requests are verified as its document was (TLS 1.3, Mozilla's
roots), so it loads no mixed content.

## Leaving the page

A new document (a link, Back, F5, a typed address) cancels the old page's
requests: the one on the network is closed and the waiting ones are
answered as cancelled. Then the kernel stops the old renderer, and its
scripts with it. Esc on a page that is not loading stops its requests too
("Stopped the page's requests").

## Isolation

Remote scripts run only in the isolated renderer: a process with no files,
network, window or console, one per document. The browser that fetches for
it never parses HTML, CSS or JavaScript. The kernel lets the browser reach
only ports 80 and 443 of public addresses ([HTTPS](browser-https.md)), so a
page cannot reach the local network through it either.

## Protocol

The renderer and the browser exchange four more messages
([web_render_ipc.h](../include/kos/web_render_ipc.h)):

| Message | Way | |
| --- | --- | --- |
| `FETCH` | renderer to browser | `kos_web_fetch_t`: a request id, its kind (script or fetch) and the address as the page wrote it |
| `CANCEL` | renderer to browser | a request id that is no longer wanted |
| `REPLY` | browser to renderer | `kos_web_reply_t`: how it ended (`OK`, `BLOCKED`, `FAILED`, `TOO_LARGE`, `CANCELLED`, `BUSY`), status, MIME type, charset, the final address, the body's length |
| `BODY` | browser to renderer | the request id, then up to 16 KiB of the body |

Every `FETCH` gets one `REPLY`. An `OK` reply is followed by its body in
`BODY` messages, before the next reply. The kernel checks each message's
type for its direction and its exact length.

## Code

- [browser_offline.c](../user/browser_offline.c): the request queue, the
  origin checks and the redirects (`fetch_next`, `fetch_done`).
- [webrender.c](../user/webrender.c): requests out, replies and bodies in,
  external scripts in turn.
- [webrender_js.c](../user/webrender_js.c): scripts run in steps
  (`webjs_start`, `webjs_external`), and `webjs_fetched`.
- [js_dom.js](../user/js_dom.js): `fetch`, `Response`, `Headers`,
  `AbortController`.

## Tests

- `tools/js_dom_test.py` (host): external scripts in order, a missing one, a
  throwing one; `fetch` of the page's origin, a 404, another origin refused,
  an abort, POST and control characters refused, the 17th request.
- `tools/tests/web_renderer_policy_test.c` (host): the new messages' types,
  directions and lengths.
- `tools/tests/browser_egress_test.cpp` (host): the browser's egress, built
  as the normal image and as the lab below.
- `tools/browser_fetch_test.py` (QEMU, CI): two origins. The lab build
  (`-DKOS_WEB_FETCH_LAB=ON`, never the normal image) lets the browser reach
  two QEMU fixtures, `http://10.0.2.100` (A) and `http://10.0.2.101` (B),
  served by [browser_fetch_fixture.py](../../tools/browser_fetch_fixture.py).
  A's page runs its own external script, not B's; `fetch` of A answers, of B
  is refused, a redirect from A to B is refused and one within A followed;
  an abort rejects. B's log must show that it was asked nothing. Leaving a
  page with an open request must close that connection.
- `ring3-browser-offline-test`: kos:/javascript-dom's fetch is refused by
  the browser (built-in pages fetch nothing).

    cmake -S . -B build-fetch -DKOS_WEB_FETCH_LAB=ON
    cmake --build build-fetch --target iso diskimg
    python3 tools/browser_fetch_test.py build-fetch/mykernel.iso build-fetch/images/kos-seed.img
