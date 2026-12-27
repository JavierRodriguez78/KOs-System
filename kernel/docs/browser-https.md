# KOs Browser: read-only HTTPS navigation (#171)

KOs Browser opens public web pages in the normal image. It needs no build
profile. The browser stays a Ring 3 program. It fetches pages, but never
reads them: each document is parsed, drawn and scripted by its own
[isolated renderer process](browser-renderer-ipc.md), which has no files,
network or window. A page's scripts may load scripts and data from the
page's own origin only, through the browser ([fetch](browser-fetch.md)).

## What it opens

- **https://** addresses, and addresses typed without a scheme
  (`www.example.org` opens `https://www.example.org/`). The connection uses
  TLS 1.3 only, verified against Mozilla's roots with their restrictions
  ([KCA2](browser-trust.md)). The client never falls back to TLS 1.2 and
  never retries over HTTP.
- **http://** addresses, only when the user types them. The status line
  marks them **Not secure** in the warning color.
- A link or redirect from an HTTPS page to http:// is blocked ("Blocked: the
  link leaves HTTPS (type it to open it)"). The client follows at most
  [5 redirects](browser-url-policy.md).
- The HTML document is fetched, and what its scripts ask for from its own
  origin (#172: external scripts, `fetch()`). Images and style sheets are
  not. An HTTPS page's requests are HTTPS too, so it loads no mixed content. Pages are read with the
  browser's own style (black on white), then their `<style>` sheets (#174,
  [web_page_css.h](../user/web_page_css.h): screen and all media, whole
  rules up to the [cascade's](browser-css.md) 8 KiB and about 100 rule blocks) and
  their inline `style` attributes. A page whose sheets go past the
  cascade's other budgets is drawn without them. Linked sheets
  (`<link rel=stylesheet>`) are not fetched. Latin-1 and invalid UTF-8 are
  decoded. A page larger than the layout budget is cut short, and the
  status line says so.

The bundled `kos:/` pages and `file://` rejection are unchanged ([offline
browser](browser-offline.md)).

## Status line

| Shown | Meaning |
|---|---|
| `Secure \| host \| TLSv1.3 suite` | Chain, signatures, name and Mozilla rules verified, with trusted UTC |
| `Secure, time not verified \| host \| …` | The same, but the dates were checked against the RTC ±1 day (no `utc_reference=` on the boot line, the default image) |
| `Not secure \| host` | Plain HTTP, typed by the user |
| `Not secure: the certificate has expired` (and similar) | Verification failed. The page is not shown |
| `Secure connection refused …` | The server does not offer TLS 1.3 |
| `Blocked: the browser reaches only public web servers (ports 80, 443)` | The kernel refused the address or port |
| `HTTPS unavailable: no trusted entropy source` | The boot has no `entropy=rdseed` / `rdseed-vm` |

The time rule matches ipinfo's ([ipinfo TLS](ipinfo-tls.md)). Without
trusted UTC the verdict is provisional, never silent.

## Network grant

The kernel grants role `TcpBrowser` only to the verified system image
`/bin/browser.uelf` (any user), whether it starts from the desktop or a
terminal. A private copy gets no network. The grant allows:

- the browser's own DNS lookups (`KOS_USER_DNS`), and
- TCP clients (`OpenMailboxBrowser`) only to ports 80 and 443 of public
  IPv4 addresses, through the gateway (`BrowserEndpoint`,
  [web_egress.hpp](../include/net/web_egress.hpp)). The kernel refuses
  private, loopback and on-link addresses (for example QEMU's 10.0.2.2) and
  all other ports. The kernel's packet filter checks every segment again
  (`BrowserPacket`).

The browser has no file access beyond its own image.

## Code

- [browser_net.c](../user/browser_net.c): nonblocking DNS → TCP → TLS 1.3 →
  [HTTP/1.1](browser-http.md), with a timeout for each stage. The
  User-Agent is `KOs-Browser/0.1`.
- [browser_offline.c](../user/browser_offline.c): address bar, history of
  URLs (16), status line, and the frames its renderer draws.
- [webrender.c](../user/webrender.c): the renderer (HTML, CSS, layout,
  Latin-1 decoding, painting), one process per document.
- [web_roots.h](../user/web_roots.h): the KCA2 bundle's pinned SHA-256,
  shared with ipinfo. `tools/ipinfo_cert_host_test.py` checks that it
  matches `tools/mozilla_roots.py`.

## Testing

Offline (CI, no network card): `ring3-browser-offline-test` now also checks
that `https://example.com/` reports "HTTPS unavailable" without entropy.

Real Internet (manual, not in CI). The test boots with `entropy=rdseed-vm`
and QEMU's user network:

    python3 tools/browser_https_test.py build/mykernel.iso build/images/kos-seed.img

It checks a secure page (www.example.org, "Secure, time not verified", the
text on the page) and the same page over http:// ("Not secure"). It also
checks an expired certificate (expired-ecc-dv.ssl.com), a TLS 1.2-only
server (tls-v1-2.badssl.com), the gateway host 10.0.2.2 and port 8443, which
must all be refused or blocked.
Some networks reset TLS to example.com. The test uses www.example.org.
