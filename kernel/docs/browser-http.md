# HTTP/1.1 bounded client laboratory (#170)

This implements a freestanding incremental HTTP/1.1 client core in Ring 3,
tested over controlled local IPv4 transport. Its framing follows the
relevant portions of [RFC 9112](https://www.rfc-editor.org/rfc/rfc9112.html).
No public browser networking is enabled. The TLS/X.509 projects (#166/#168)
remain independent: the HTTP entry point explicitly rejects HTTPS, rather
than letting it fall back to plaintext or accepting a test certificate.
Later HTTPS integration must bind the normalized URL origin to the verified
production TLS adapter, including authenticated shutdown for close-delimited
responses. No boolean supplied by a renderer can bypass that gate.

## Behavior

- GET and HEAD only. Parse and validate the absolute URL with the existing
  #155 parser; use origin-form path plus query (never fragment), and the
  normalized host and nondefault port in Host. Always send Connection: close
  and Accept-Encoding: identity. No credentials, cookies, compression, proxy,
  POST, upgrades, keep-alive reuse, persistent cache, HTTP/2 or HTTP/3.
- Strict HTTP/1.1 status and CRLF, case-insensitive header names, bounded
  header count/length (sites send several KiB of Content-Security-Policy
  and cookies: such a field, which the client never reads, may run past the
  line bound, unread; Content-Length, Transfer-Encoding, Content-Encoding,
  Content-Type, Location and trailers must fit), up to 4 informational responses (not 101). Negative
  or overflowing lengths, obsolete folding, whitespace before colon, duplicate
  Content-Length (even identical), conflicting Transfer-Encoding/Content-Length,
  invalid chunk delimiters and truncation fail explicitly.
- Fixed Content-Length, chunked (no chunk extensions in this MVP), and orderly
  EOF-delimited responses. HEAD, 204 and 304 do not return a body; illegal
  204 framing is rejected. Trailers never modify framing or representation
  metadata. Extra bytes read in the last block are rejected; any additional
  bytes after completion are discarded with the connection, never reused.
  Close-delimited plaintext has the inherent limitation that a premature
  orderly peer FIN is indistinguishable from a complete response.
- Content-Type MIME and charset parsed as bounded tokens, lowercased;
  unsupported charsets and media remain a renderer decision. No MIME sniffing.
  Content-Encoding other than identity and transfer encodings other than
  chunked are refused. Gzip is deliberately not negotiated or decompressed
  without an independently maintained and bounded decompressor port.
- The redirect helper recognizes 301/302/303/307/308, resolves Location
  relative to the normalized previous URL and delegates authorization, origin
  and hop count to #155. It returns a target but performs no I/O. Caller
  retains the first document, increments the redirect count (max 5) and
  opens a fresh authorized connection. Cross-origin subresource redirect,
  local URL and downgrade are forbidden; HTTPS targets may be classified
  but cannot be opened by this plaintext-only laboratory.

## Resource contract

One step makes at most one nonblocking transport read/write (512 bytes) and
parses at most that many incoming bytes. Monotonic time is checked in every
step; expiration, rollback and cancellation are terminal. Caller owns the
socket and must close or cancel it after any terminal result. No allocation
inside the HTTP core; caller supplies private body storage and a client object.
Never emit a representation to the renderer until the full response succeeds;
on failure body_len is zero even if staging bytes exist.

| Resource | Bound |
| --- | ---: |
| Request/URL | URL #155 limits; request buffer 1,456 bytes |
| Header/status/trailer cumulative bytes | 32 KiB, counted and never stored |
| Individual line / number of fields | 1,200 bytes / 64 total |
| A longer header field the client does not read | its name must fit and be valid; the rest of the line is counted and skipped (#174) |
| Chunk count / received wire | 8,192 / 2 MiB |
| Body | caller limit, at most 1 MiB |
| Total operation deadline | at most 30 s; no idle-reset extension |
| Work per step | one I/O, up to 512 bytes |

The laboratory guest supplies a fixed 64 KiB body buffer and uses the existing
root-authorized opt-in TCP broker on a controlled port 80. The GUI check holds
the server response until an independent terminal tab produces output; that
proves an active empty HTTP read does not block the other tab. It is not a
claim that browser IPC or all renderer cancellation paths are integrated.

## Running

    gcc -std=c99 -O1 -g -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined -fno-pie -no-pie -I kernel/user kernel/user/web_http.c kernel/user/web_url.c tools/tests/web_http_test.c -o /tmp/web-http-test
    /tmp/web-http-test
    python3 -B tools/web_http_build.py /tmp/http.uelf
    cmake -S . -B /tmp/kos-http -DKOS_TCP_LWIP=ON -DKOS_USER_NET_WEB=ON
    cmake --build /tmp/kos-http --parallel 4 --target iso diskimg
    unshare --user --map-root-user --net bash -ec 'ip link set lo up; export KOS_QEMU_ACCEL=tcg; python3 -B tools/web_http_qemu_test.py /tmp/kos-http/mykernel.iso /tmp/kos-http/images/kos-seed.img /tmp/http.uelf'

The harness modifies only a newly extracted temporary GRUB configuration to
explicitly authorize VM entropy, uses disposable images and forwards requests
to controlled loopback peers only. The original seed and ISO are unchanged.

## Local evidence (2026-12-22)

Base main revision `9484275fb8f394cc2a70c80da80ae4819938ce6a`.
The reference ISO was rebuilt in the prior TLS laboratory from
`6d3e5b2`, whose only differences against this kernel base are TLS
laboratory files and documentation; HTTP is a separately linked user ELF.
The protected ELF32 is 18,020 bytes (R-X/RW segments, no unresolved
symbols), SHA-256
`766a0b08c685907088e0dcd638ac607a1eb208a70c4fefdc9fec7f2bce4fe4e5`.
41 host test groups passed under ASan/UBSan, including response
fragmentation across 1/7/31 bytes, 1,024 malformed byte streams, framing
limits, prohibited schemes and redirects, and clock/cancel failures.

| Controlled local peer | QEMU 1 vCPU | QEMU 4 vCPU |
| --- | --- | --- |
| GET Content-Length | PASS | PASS |
| HEAD, metadata only | PASS | PASS |
| Chunked exact body | PASS | PASS |
| Conflicting framing rejected | PASS | PASS |
| Silent peer timeout | PASS | PASS |
| Explicit cancellation | PASS | PASS |
| GUI: other tab produces output before HTTP response; first tab exits 0 | PASS | PASS |

Initial GUI automation missed the first clipped pixel of the success
marker; the captured framebuffer showed the HTTP success and Ring 3
exit 0. The final rerun detected the marker suffix and completed both
CPU counts. The host/UI interaction to draw the second tab's result
took 1,585 and 1,599 ms, respectively; this is not guest latency p95.
No physical hardware, public network, production TLS or full browser
navigation result is asserted.
