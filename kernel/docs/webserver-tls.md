# HTTPS: TLS 1.3 for the web server (#619)

`webserver serve --https` serves the same read-only site as
[webserver-static](webserver-static.md) over TLS 1.3. It is part of the web
server epic (#613). The server is never reachable in clear instead: if TLS
cannot start, nothing starts.

```
webserver serve [ROOT] [loopback|lan|all] [PORT] [--https [--cert NAME]] [--stop-after N]
```

- **PORT** defaults to 8443 with `--https`.
- **NAME** defaults to `server`. Until the protected store (#620), the
  credentials are laboratory files (see [Credentials](#credentials)).
- **One protocol per run.** The kernel has a single server listener
  (`tcp_ipv4.cpp`, one LAN port in the packet filter), so a run serves HTTP
  or HTTPS, not both at once. The engine and `ws_server` already take turns
  between two listeners; serving both needs a second kernel listener.

## The library

The same pinned release the client side uses: Mbed TLS 4.1.2
(`kernel/vendor/mbedtls`, official archive with TF-PSA-Crypto, SHA-256
checked by `tools/kos_tls_lib.py`, Apache-2.0). Nothing is downloaded during
a build, and no cryptography of our own is added.

The server has **its own profile**, built into **its own library**:

| | client profile (ipinfo, browser) | server profile (web server) |
| --- | --- | --- |
| config | `kernel/user/web_tls_config.h` | `kernel/user/web_tls_server_config.h` |
| library | `build/.../kostls/libkostls.a` | `build/.../kostls-server/libkostls.a` |
| role | client only (`MBEDTLS_SSL_SRV_C` off) | server only (`MBEDTLS_SSL_CLI_C` off) |

The client profile does not change. Both share `web_tls_psa_config.h`:

- PSA crypto seeds its DRBG only from the platform entropy driver
  (`web_tls_entropy.c` → `KOS_SC_ENTROPY`, RDSEED);
- memory comes from a fixed buffer, not malloc;
- no filesystem, time or assembler.

What the server profile leaves out, and so can never negotiate:

- TLS 1.2 and DTLS, renegotiation;
- resumption: tickets, the session cache, PSK key exchange;
- 0-RTT early data;
- ALPN (the server speaks HTTP/1.1 only), keying-material export, max
  fragment length;
- the client role, and requests for client certificates.

What is left: TLS 1.3 handshakes with ephemeral (EC)DHE, the release's AEAD
suites (AES-GCM, ChaCha20-Poly1305) and its certificate signatures (ECDSA
P-256/P-384/P-521, RSA-PSS with keys of 2048 bits or more).

**Records.** The server's own records are at most 8 KiB
(`MBEDTLS_SSL_OUT_CONTENT_LEN`), which must also hold the certificate
chain's message. A client may send the full 16 KiB.

**Maintenance.** See [ipinfo-tls](ipinfo-tls.md#maintenance): TLS/X.509
maintenance of the 4.x series may end in April 2027, so check the status
and the security advisories before then. An advisory for the TLS 1.3
server side now concerns the web server too. To upgrade, follow
`kernel/vendor/mbedtls/UPSTREAM.md`, which also names the server profile's
tests.

## How it fits

- **Engine.** `ws_tls_ops` (`WS_PLATFORM_ABI` 2) has credentials by name
  and non-blocking server sessions ([webserver-engine](webserver-engine.md)).
  The engine never sees key bytes. A start whose credentials fail stops
  before any listener opens.
- **Connection service.** `ws_server` gives each HTTPS connection a session.
  It completes the handshake within the request's `header_timeout_ms`. A
  refused or timed-out handshake is closed without any answer. After a
  complete response the server sends close_notify.
- **Adapter** (`kernel/user/webserver/tls/ws_kos_tls.c`). It is outside the
  engine's freestanding build check because it links Mbed TLS. It is
  compiled with the server profile's flags and linked into
  `/bin/webserver.uelf` with `--gc-sections`; the ELF check finds nothing
  unresolved. The adapter does the socket I/O itself through the engine's
  net adapter (`ws_kos_net`), as Mbed TLS's non-blocking BIO:
  - after `WANT_WRITE`, Mbed TLS passes the same bytes again, which is what
    the asynchronous KOs send of #618 needs;
  - a read-ahead buffer in the socket adapter serves Mbed TLS's exact-size
    reads.
- **Memory.**
  - At most 4 sessions at once: the role's kernel stream slots, the pool
    of 3 and the busy slot.
  - Each session has a 16 KiB input and an 8 KiB output record buffer.
  - A fixed 384 KiB TLS heap holds them, the handshakes in flight and the
    parsed credentials.
  - No memory grows with load. The image is 361 KB.
- **CPU.** A whole handshake, round trips included, took 0.17 s under
  QEMU's emulation. Its ECDHE and signature steps run without pause, and
  the loop serves no other connection meanwhile: Mbed TLS's restartable
  ECC does not apply to TLS 1.3 with PSA. The other measurements are under
  [Tests](#tests).

## Credentials

`--cert NAME` reads `NAME.crt` and `NAME.key` from the caller's own
`/home/users/<uid>/tls-lab/`:

- **The chain** (`NAME.crt`), PEM or DER: the leaf first, each certificate
  issued by the next.
- **The key** (`NAME.key`), PEM or DER, unencrypted.

The adapter parses both and checks them before anything listens:

| refused when | message |
| --- | --- |
| no such files | no such certificate or key |
| the chain does not parse | the certificate chain does not parse |
| the leaf is a CA, lacks digitalSignature, or its EKU excludes serverAuth | the certificate is not for a TLS server |
| a certificate is not issued by the next one | the chain is not in order |
| the key does not parse or is encrypted | the private key does not parse (or is encrypted) |
| RSA under 2048 bits, a curve TLS 1.3 cannot use | the key type or size is not accepted |
| the key is not the leaf's | the private key does not match the certificate |
| PSA crypto cannot start | no trusted entropy for TLS |

In every case the server prints the reason and `nothing is served`, and no
listener opens. HTTP does not start in its place.

Where the key bytes go:

- the adapter wipes the file buffers once they are parsed;
- the key then lives only in its PSA slot in the TLS heap, freed with the
  credentials at stop;
- it is never printed, never in argv, never in a response.

The folder cannot be published: `webserver serve` refuses `tls-lab` or
anything inside it as the content root. The static module would not serve
`.crt` or `.key` anyway.

**This is a laboratory source, and the server says so when it starts.**

- The files are ordinary VFAT files. The kernel lets only their owner's
  programs open them (`Allowed` in `user_file_io.cpp`), but that is not a
  protected store: anything that reads the disk reads them.
- The store with explicit authorization, atomic replacement, expiry checks
  and key isolation is #620. It replaces this source.
- Neither source is in the distributed image: the credentials are made by
  the administrator (or by the tests, ephemeral).

## What a client sees

| client | result |
| --- | --- |
| TLS 1.3, any of the suites | the site, byte for byte as over HTTP |
| TLS 1.2 or older only | alert `protocol_version`, closed |
| plain HTTP, garbage | closed with at most an alert; never an HTTP answer |
| silent, or stops mid-handshake | closed at `header_timeout_ms` (10 s), no answer |
| stops reading the response | cut at `send_timeout_ms` (30 s) like over HTTP; no close_notify after a cut |
| pool full | handshake, then 503 with `Retry-After: 1` |

The log line of a connection with no TLS says why:

```
webserver: connection 7: no TLS (refused: not TLS 1.3, or malformed)
webserver: connection 9: no TLS (handshake too slow)
```

At the end the server reports that it released every TLS session and the
credentials, along with every socket, file and job:

```
webserver: TLS: 5 handshakes, 3 connections without TLS
webserver: released: 0 sockets, 0 files, 0 jobs still open
webserver: released TLS: 0 sessions, 0 credentials still open
```

## Tests

- **`kernel/tests/webserver/test_ws_server.c`** (host; part of
  `webserver_tests` and CI). A scripted fake TLS adapter covers:
  - the handshake in steps, refusal, a stall that hits the deadline, no
    session available;
  - close_notify after a response, and none after a cut;
  - the busy slot over TLS, with the handshake before the 503;
  - stop mid-handshake (sessions freed before the credentials);
  - the two listeners taking turns;
  - the request marked secure for the handler.
- **`tools/webserver_tls_host_test.py`** (target `webserver-tls-host-test`;
  CI: the Web TLS lab job). It builds Mbed TLS natively with the server
  profile, with entropy only through a driver as on KOs. It links the real
  engine, `ws_server`, static handler and adapter over host sockets, with
  ASan and UBSan. Then:
  - Python's ssl, `openssl s_client` and curl verify TLS 1.3, the chain and
    the name;
  - small files and a 512 KiB file come back exact, including three
    downloads at once;
  - EC P-256 and RSA 2048 keys work;
  - a TLS 1.2 client, plain HTTP, garbage, a silent client, half a
    ClientHello and a stalled reader are all refused or cut;
  - every bad credential set in the table above is refused at start,
    including no entropy, with nothing listening;
  - at the end, nothing is open.
- **`tools/webserver_tls_qemu_test.py`** (target `webserver-tls-test`; CI:
  lan-console). It runs in QEMU with 1 and 4 vCPU. The credentials are
  ephemeral, made by OpenSSL for `kos.test` and 127.0.0.1. It checks:
  - refusals at start: missing, mismatched and malformed credentials, and
    publishing the key folder;
  - Python, OpenSSL and curl verify TLS 1.3, and every file matches a
    reference server;
  - three 512 KiB downloads at once;
  - a TLS 1.2 client, plain HTTP, garbage and half a ClientHello are
    refused, with nothing in clear;
  - Ctrl+C mid-transfer leaves prefixes only (the kernel ends the process
    and releases what it held);
  - `--stop-after 8` ends with 5 handshakes, 3 connections without TLS and
    nothing open;
  - the key's bytes appear in no response and not on the screen;
  - the site is unchanged.

Measured in QEMU (TCG, i386):

| | 1 vCPU | 4 vCPU |
| --- | --- | --- |
| TLS 1.3 handshake (Python client, EC P-256) | 0.17 s | 0.19 s |
| one 512 KiB download by curl | 37 KiB/s | 35 KiB/s |
| three 512 KiB downloads at once | 53.6 s (29 KiB/s in all) | 41.3 s (37 KiB/s in all) |

The speeds are those of HTTP over the same kernel TCP path (#618: 512-byte
mailbox writes, one per 10 ms worker round), which sets the ceiling
(#626).

Not covered here:

- **The KOs browser as a client.** Its egress policy does not reach
  loopback or the local network.
- **The KOs TLS client in the same program.** Its profile and the server's
  are separate libraries, and one program cannot link both.
- **x86-64.** The web server program is i386 only for now (#624/#625), and
  so is the TLS library.
- **A client that stops reading, in QEMU.** QEMU's user network buffers the
  whole response; the host test covers it.
