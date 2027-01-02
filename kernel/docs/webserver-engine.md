# Web server engine, configuration, handlers, HTTP and connections (#614, #628, #616, #618, #619)

The native web server (epic [#613](https://github.com/JavierRodriguez78/KOs-System/issues/613))
is one engine that the Ring 3 service, the `webserver` command (#622) and its
window (#623) share. This part defines that engine, its configuration, its
contract with the platform (#614), the handler contract with its router
(#628), the HTTP/1.1 parser and responses (#616) and the connection
service that serves them (#618). Listening is #615
([tcp-server-listen](tcp-server-listen.md)).

Every file below builds unchanged as i386 Ring 3 (ELF32) and x86-64 Ring 3
(ELF64). The build check compiles and checks both on every run.

| File | What it is |
| --- | --- |
| `kernel/user/webserver/ws_config.{h,c}` | configuration model: defaults, rules, text file, IPC record |
| `kernel/user/webserver/ws_engine.{h,c}` | engine: states, handler registry, start/stop, status record |
| `kernel/user/webserver/ws_handler.h` | handler contract (`WS_HANDLER_API` 1) |
| `kernel/user/webserver/ws_request.{h,c}` | normalized request handed to handlers, route match |
| `kernel/user/webserver/ws_router.{h,c}` | route selection by prefix and extension |
| `kernel/user/webserver/ws_exchange.{h,c}` | response transport: checks, exact length, deadline, cancel |
| `kernel/user/webserver/ws_static.{h,c}` | first handler: HTML/CSS files from the content root |
| `kernel/user/webserver/platform/ws_kos_{net,fs}.{h,c}` | KOs adapters: sockets (#615) and the read-only web root (#617) |
| `kernel/user/webserver/ws_http.{h,c}` | HTTP/1.1 server parser (GET/HEAD) and response heads (#616) |
| `kernel/user/webserver/ws_server.{h,c}` | connection service: pool, deadlines, 503, streaming, stop (#618) |
| `kernel/tests/webserver/test_ws_server.c` | connection service with scripted clients |
| `tools/webserver_async_qemu_test.py` | the service in QEMU, against a reference server |
| `kernel/tests/webserver/test_ws_http.c` | parser and response tests, reproducible fuzz |
| `kernel/tests/webserver/test_ws_engine.c` | host tests with fake adapters |
| `tools/webserver_build_check.py` | builds the engine for i386 and x86-64 Ring 3 and checks its symbols |

Run both with `cmake --build <dir> --target webserver_tests` in either build
profile (i386 or `-DKOS_ARCH=x86_64`). CI runs them in the default LAN job.

## Rules the engine keeps

- **Nothing runs by default.** A new engine is `STOPPED` with HTTP and HTTPS
  off, no content root, 127.0.0.1, and ports 8080 and 8443 suggested.
  Configuring never opens anything. Only `ws_engine_start` does.
- **No platform code inside.** The engine calls only the adapters it is given.
  The build check links `ws_config.c` and `ws_engine.c` with the i386 Ring 3
  flags (ELF32) and the x86-64 SDK flags (ELF64). It then requires that they
  reference no outside symbol except `memcpy`, `memset`, `memmove` and
  `memcmp`, and that they contain no `int`, `syscall` or `sysenter`
  instruction. So the engine has no system calls and no UI.
- **All or nothing.** If a start fails, the engine closes what it had opened,
  newest first, and stays `STOPPED` with the error and the setting at fault.
  A stop always ends `STOPPED` with nothing held, even if a close fails. In
  that case the first failure is returned.
- **No silent downgrade.** If HTTPS is on and the platform has no TLS adapter,
  the start is refused. HTTP does not start on its own instead.
- **Rejected means unchanged.** Parsing, decoding and `ws_engine_set_config`
  either accept the whole configuration or leave the last valid one as it
  was.
- **Frozen while running.** The configuration and the handler list change
  only while `STOPPED`. Live reload is #621.

## Configuration file

The file is plain ASCII text with `key = value` lines. `#` starts a comment.
The first setting must be the format and its version:

```
format = kos-webserver 1
root = /home/users/1000/www
listen = 127.0.0.1
expose = loopback          # loopback | lan | all
privileged_ports = deny    # allow: ports under 1024
http = on
http_port = 8080
https = off
https_port = 8443
tls_min = 1.3
certificate = site         # name in the protected store (#620)
max_connections = 4
buffer_bytes = 4096
request_line_max = 1024
header_bytes_max = 4096
header_count_max = 32
header_timeout_ms = 10000
send_timeout_ms = 30000
file_bytes_max = 4194304
handlers = static
route = / static .html,.htm,.css
```

Keys that are not given keep their defaults. These are refused, and the
error names the setting and, for text, the line:

- an unknown key, a key given twice, or a line without `=`;
- a missing or other format, or a version other than 1;
- control characters, NUL, bytes ≥ 0x80, a lone CR, a line over 255 bytes or
  text over 4096 bytes.

`ws_config_format` writes the canonical text. Parsing it gives back the same
configuration.

### Values and their rules

| Setting | Accepted |
| --- | --- |
| `root` | empty (not set), or `/home/users/<uid>/<dir>[/…]` (a folder inside one user's home, never the home itself), or `/srv/<dir>[/…]`. At most 127 characters. Each component has 1 to 63 of `A-Z a-z 0-9 - _ .`, does not start with `.` (no `.`, `..` or hidden folders), and no `//`. `/`, `/etc`, `/bin`, `/var`, `/tmp` and anything else are refused. This string check is only the first line of defence. #617 opens the root read-only and resolves every request through that handle, never by prefix alone. |
| `listen`, `expose` | A strict dotted quad: no leading zeros and no names. 127.x.y.z needs `loopback`, one LAN address needs `lan`, and 0.0.0.0 (every interface) needs `all`. Any other pairing is refused. 0/8 (except 0.0.0.0), multicast, reserved addresses and broadcast are refused. |
| `http_port`, `https_port` | 1 to 65535. The two must differ, even when one side is off, so turning it on later cannot clash. Ports under 1024 need `privileged_ports = allow`, and #615 also checks authorisation. |
| `tls_min` | only `1.3` |
| `certificate` | 0 to 31 of `A-Z a-z 0-9 - _`. It is required when `https = on`. It is a store name, never a file path or key bytes. |
| `http`/`https` | `on` or `off`. A root is required when either is on. |
| limits | `max_connections` 1 to 16, `buffer_bytes` 1024 to 16384, `request_line_max` 64 to 8192 (and ≤ `header_bytes_max`), `header_bytes_max` 512 to 16384, `header_count_max` 1 to 64, `header_timeout_ms` 100 to 60000, `send_timeout_ms` 100 to 300000, `file_bytes_max` 1 to 64 MiB. Besides these ranges, `max_connections × (buffer_bytes + header_bytes_max)` must fit in 256 KiB. |
| `handlers` | 1 to 8 comma-separated ids of 1 to 15 characters from `a-z 0-9 -`, with no duplicates. Every id must also be registered in the engine. Otherwise `ws_engine_set_config` refuses the configuration. The default is `static` (HTML/CSS). |
| `route` | `PREFIX HANDLER .ext[,.ext…]`, and the key may be repeated, up to 8 routes. The prefix is `/` or a canonical folder with the root's character rules. The handler must be enabled in `handlers`. There are 1 to 4 extensions, each a dot and 1 to 8 of `a-z 0-9`: lowercase only, so `.PHP` and `.php` cannot differ. The same prefix, with case ignored as on FAT, may not list one extension twice. Giving any `route` line replaces the default route `/ static .html,.htm,.css`. |

## IPC records

The service and its front ends exchange fixed records, not C structs. Each
field is written byte by byte in little endian, with its offset documented in
the source. There are no pointers and no host word size in them, so i386 and
x86-64 produce and accept the same bytes. The tests check a golden checksum
of the default record.

- Configuration: `"KWSC"`, version 1, 1316 bytes, including 8 route slots of
  121 bytes each. Strings are NUL-padded with zeros after the NUL, unused
  handler, route and extension slots are zero, and the 4 reserved bytes are
  zero. Decoding refuses any other bytes and validates the
  result. So each configuration has exactly one encoding. The tests flip
  every bit of a record: each changed record is either refused, with the
  output unchanged, or accepted and re-encoded to exactly the same bytes.
- Status: `"KWSS"`, version 1, 56 bytes. It holds the state, the last error
  and its setting, the configuration generation, the address and exposure,
  which listeners are open, the ports, the connections, the uptime, and the
  counts of starts, failed starts and stops.

Results (`enum ws_result`) and settings (`enum ws_field`) have stable
numbers, so the service, the command and the window report the same values.

## Platform adapters

`ws_platform` (version `WS_PLATFORM_ABI` = 2 since #619 added the TLS
sessions) gives the engine typed
function tables and one `ctx` pointer. Every resource is an opaque
`int32_t` handle that an adapter returns. If an adapter reports success
without a valid handle, the engine treats it as a fault (`WS_E_ADAPTER`).

| Table | Required | Used for |
| --- | --- | --- |
| `net`: listen, accept, recv, send, close | yes | listeners and connections (#615, #618). Non-blocking: `WS_E_AGAIN`. On KOs: `platform/ws_kos_net.c` ([tcp-server-listen](tcp-server-listen.md)) |
| `fs`: open_root, open, size, read, close | yes | read-only root handle, files inside it only, 64-bit sizes (#617) |
| `clock`: monotonic_ms, utc_seconds | yes | deadlines, uptime, Date headers (#160) |
| `entropy`: fill | yes | TLS and identifiers (#153) |
| `tls`: open_credentials, close, session_open, handshake, recv, send, shutdown, session_close | no | certificate and key by name (the engine never sees key bytes), and the server side of TLS 1.3 on an accepted socket, non-blocking (#619, [webserver-tls](webserver-tls.md)). Without it HTTPS cannot start |
| `log`: event | no | fixed engine messages, never client data |
| `stop_requested` | no | the process was asked to stop. `ws_engine_poll` then stops |
| `arena`, `arena_size` | yes | per-connection buffers, cleared on start and stop |

## Handlers and routes (#628)

Handling a request has four separate parts:

1. The **parser** (#616) checks framing, headers and limits. It then fills a
   `ws_request`: the method (GET or HEAD), the path decoded once, the raw
   query, and up to 16 parameters. Handlers never see raw header bytes.
   Every field is bounded, and parameters are 16-bit offsets into the
   query, not pointers. So the same record can later be passed to a Ring 3
   worker (#629) on either architecture.
2. The **router** (`ws_route_request`) first checks that the path is
   canonical. It refuses empty, `.` or `..` segments, hidden names, `\`,
   `%` (a second decoding), `:`, `* ? " < > |`, control bytes, a segment
   ending in `.` or a space (FAT drops those), and 8.3 aliases such as
   `INDEX~1.HTM`. A path ending in `/` stands for its `index.html`. Among
   the routes whose prefix covers the path at a segment boundary (case
   ignored), the longest prefix that lists the path's extension wins.
   - Some prefix covers the path but no route lists its extension: **403**.
     This is how `.php` is refused when no PHP route is active. It is never
     served as a file.
   - No prefix covers the path: **404**.
3. The **handler** produces the body. Handlers are registered by the service
   in code (`ws_engine_register_handler`). There is no loading of
   `.so`/DLL files.
   - Each handler declares `WS_HANDLER_API` (1), an id, its kind, the
     extensions it accepts, and the operations `open`, `read`, `cancel` and
     `close`.
   - A route may only send a handler extensions it declared. Otherwise
     `ws_engine_set_config` refuses the configuration (`route`).
   - **Static** handlers get the file adapter and the read-only root handle.
     They can never declare a code extension (`ws_is_code_extension`:
     `.php`, `.phtml`, `.phar`, `.cgi`, `.pl`, `.py`, `.asp`, `.jsp`,
     `.shtml`, executables and so on).
   - **Dynamic** handlers get no file adapter, no root, no network and no
     TLS keys.
4. The **exchange** (`ws_exchange_*`) is the response transport.
   - Before any byte leaves, it checks what the handler announced
     (`ws_response_head`): a known type, one its kind may send (static:
     HTML or CSS; dynamic: also plain text), zero flags, and a length
     within `file_bytes_max`. Otherwise the result is **500**.
   - It then pulls exactly that many bytes, in reads no larger than what
     is left. A handler that ends short, returns more than it was asked
     for, fails, or keeps answering `WS_E_AGAIN` for longer than
     `send_timeout_ms` is cancelled and closed. The connection is then
     closed, never padded. That deadline measures the handler only: time
     spent waiting for a slow client between reads is the connection's
     limit (below), so a large file is not cut short.
   - HEAD opens and closes the job without reading.
   - `ws_exchange_cancel` cancels, and calling it again does nothing.

`ws_http_status` maps results to statuses:

| Status | Results |
| --- | --- |
| 200 | OK |
| 400 | invalid |
| 403 | forbidden, limit |
| 404 | not found |
| 405 | method |
| 414 | too long |
| 431 | headers too large |
| 503 | again, full, timeout, not running |
| 500 | anything else |

The first handler is `ws_static`. It is a static handler with id `static`
and extensions `.html`, `.htm` and `.css`. It labels their content
`text/html` or `text/css` and opens the routed path below the root through
the root handle. It streams in bounded reads, with 16 jobs at most; a 17th
gets 503. Files over `file_bytes_max` get 403. A file that shrinks while it
is being read makes the exchange fail. On KOs it opens files through the
kernel's read-only web root (#617): exact names, served types only, and
reads that fail once the file changed. See
[webserver-static](webserver-static.md), which also describes
`webserver serve`.

A second handler needs no change in the core. It is registered and routed
like the first. The tests show this with a simulated dynamic handler on
`/app` for `.sim` and `.php`.

## HTTP/1.1 parser and responses (#616)

`ws_http` is the server side of HTTP/1.1 ([RFC 9110](https://www.rfc-editor.org/rfc/rfc9110.html),
[RFC 9112](https://www.rfc-editor.org/rfc/rfc9112.html)). It reads one request per connection,
read only. It shares no code with the browser's HTTP client.

- **Incremental.** `ws_http_feed` takes whatever bytes arrived, even one at
  a time, and returns `WS_E_AGAIN` until the request is complete. Each
  error is decided at the first byte that causes it, so the result and the
  bytes consumed do not depend on how the request was split into packets.
  The parser holds about 2.4 KiB per connection and never allocates.
- **Request line.** `method SP origin-form SP HTTP/1.x CRLF`, with one
  space only. One empty line before it is ignored (RFC 9112 2.2).
  - GET and HEAD are served. Any other valid method is **405** with
    `Allow: GET, HEAD`, and its headers and body are never read.
    Methods are case sensitive.
  - The target must start with `/`. There is no absolute-form (proxies),
    no `*`, no authority-form and no fragment. The path bytes are
    RFC 3986 `pchar`, and it is percent-decoded once. A decoded `/`, NUL or
    control byte is **400**, so a path has one meaning only. The router
    then refuses `%`, dot segments and the rest. The query stays encoded.
  - HTTP/1.0 and 1.x are accepted. Any other version is **400**.
- **Headers.** CRLF only: a bare CR or LF is **400**, never a new header
  (CRLF injection). Obsolete folding and a space before `:` are **400**.
  Values are visible ASCII, UTF-8 bytes, spaces and tabs. Exactly one
  valid `Host` is required, also for HTTP/1.0. `Upgrade`, `Expect` and
  `Connection` options are ignored.
- **No body, no ambiguity.** `Transfer-Encoding` is **400**.
  `Content-Length` is accepted once and only as 0. A second one, a list, a
  sign or a non-zero value is **400**. So the request ends with its header
  section. Bytes after it (pipelining, smuggling attempts) are not read:
  the response closes the connection.
- **Limits** come from the configuration (`ws_http_limits_from`):
  - The request line is bounded by `request_line_max`, CRLF excluded. A
    target that leaves no room for ` HTTP/1.1` is **414**; a limit met
    in the method is **400**.
  - The decoded path (1024 bytes) and the raw query (1024) are bounded;
    past either limit, or past 16 query parameters, the result is **414**.
  - The header section is bounded by `header_bytes_max` bytes (final CRLF
    included) and `header_count_max` lines: **431**.
  - The Host value takes at most 255 characters.
  - The parser counts the bytes consumed, the request-line bytes, the
    header bytes and the header lines, so #618 can measure them.
- **Time.** `ws_http_expire` is for the `header_timeout_ms` deadline: **408**.
  `ws_http_end_of_input` handles a client that closes: with nothing sent
  there is no response; a partial request is **400**.
- **Responses.** `ws_http_write_head` writes the 200 head: `Date` (when the
  clock gives UTC), the type, the exact `Content-Length` and
  `Connection: close`. It then adds the security headers
  `X-Content-Type-Options: nosniff`, `X-Frame-Options: SAMEORIGIN` and
  `Referrer-Policy: no-referrer`. HEAD gets the same head without a body.
  - `ws_http_write_error` writes 400, 403, 404, 405, 408, 414, 431, 500 or
    503. The body is fixed `text/plain` such as `404 Not Found`, plus
    `Cache-Control: no-store` and `Content-Security-Policy: default-src
    'none'`.
  - No response contains client text, a server version or a secret.
  - `ws_http_exchange_head` picks one or the other for an exchange.
  - The writer uses 32-bit arithmetic only, because i386 Ring 3 has no
    libgcc.

`test_ws_http.c` (with ASan and UBSan) covers:

- normal GET and HEAD, parameters and the secure flag;
- every split point and byte-by-byte feeding of valid and invalid
  requests;
- pipelining and smuggling: the bytes after the request are not read;
- Host missing, repeated, empty, too long or malformed;
- 14 ambiguous Content-Length and Transfer-Encoding forms;
- 40 malformed request lines and headers;
- CRLF injection through CR, LF, NUL, folding and encoded paths;
- eleven other methods and the HTTP/2 preface;
- every limit, at its value and one past it;
- decoding once, end of input and timeout;
- exact response bytes, IMF dates against the host's `gmtime`, and
  exchanges;
- 200 000 fuzz rounds with a fixed seed. The seed is printed, and the
  test takes another one as its argument. Each round mutates a valid
  request or uses random noise, and checks that the outcome does not
  depend on splitting and that an accepted request is sound.

## Connection service (#618)

`ws_server` turns a running engine into the HTTP service. It holds a fixed
pool of connections. Each has its parser, its exchange and one buffer of
`buffer_bytes` from the engine's arena. It does no allocation and no system
call, and it never waits: every socket call is the adapter's non-blocking
one.

- **One turn** (`ws_server_poll`) honours a stop request, accepts at most
  one connection, then visits every connection from a rotating start,
  each for at most four steps (a recv, a send or a handler read). It
  returns how many steps made progress. With 0, the caller sleeps: a
  Ring 3 loop that never sleeps starves the kernel's network worker
  ([webserver-static](webserver-static.md)).
- **Reading.** Bytes go to the incremental parser as they come. The
  request has `header_timeout_ms` (**408**). A client that leaves without
  asking anything is closed with no response.
- **Sending.** The head first, then the body one buffer at a time: read
  from the handler, then written, maybe in several partial writes, before
  the next read. So memory does not grow with file size, and exactly
  Content-Length bytes leave. A response is cut (closed, never padded)
  when the client takes no byte and the handler gives none for
  `send_timeout_ms`, or when it lasts longer than `send_timeout_ms` plus
  1 s per 8 KiB of body (a client slower than 8 KiB/s), or when the
  client resets.
- **Full.** With every pool connection busy, one more slot reads the next
  request (for at most 2 s) and answers **503** with `Retry-After: 1`.
  With that slot busy too, new connections wait in the kernel's backlog.
  So never more than `max_connections` + 1 sockets are open.
- **Stop.** `ws_server_stop` cancels every exchange, closes every socket
  and stops the engine (listeners, root, credentials). A listener that
  fails stops new accepts, and the open connections finish.
- **Counters** (`ws_server_stats`): accepted, responses by class, busy,
  timeouts, clients gone, handler failures, open and peak, body bytes. A
  callback hears about every finished connection: number, status, the
  reason (the parser's or the exchange's result), how it ended, body
  bytes and time.
- `accept_limit` stops accepting after that many connections. The ones
  already accepted finish (`webserver serve --stop-after N`).
- **HTTPS (#619).** With both listeners open they take turns. A
  connection from the HTTPS listener gets a TLS session and first
  completes its handshake, within the request's own `header_timeout_ms`
  (the busy slot's 2 s start after it). A refused, timed-out or impossible
  handshake is closed with no answer at all (`WS_END_TLS`): there is no
  channel to answer on, and nothing is ever sent in clear there. After a
  complete response the server sends close_notify (at most 1 s), then
  closes; after a cut it does not. Counters: handshakes completed,
  connections without TLS. Details in [webserver-tls](webserver-tls.md).
- **Certificate reload (#620).** `ws_engine_reload_credentials` opens the
  configured certificate again while running. On success new connections
  use it and the old handle is closed (the adapter keeps it for the
  sessions still on it); on failure nothing changes. The web server calls
  it when the store's record is replaced
  ([webserver-certstore](webserver-certstore.md)).

### The KOs side

The kernel gives the web server role four stream slots
([tcp-server-listen](tcp-server-listen.md)), so `webserver serve` runs a
pool of 3 plus the 503 slot. The arena is 3 × (4 KiB + 4 KiB), and the
whole `ws_server` is 64 000 bytes of static memory, sized for 16
connections. The adapter's `send` no longer waits. It hands up to 512
bytes to the TCP worker (the kernel copies them) and returns `WS_E_AGAIN`.
The call after the worker's answer reports how many bytes were taken. So
the writes of all connections go out in the same worker round. `close`
still waits for the worker's answer to send its FIN (one round, about
10 ms, once per connection). While a turn has nothing to do, the loop sleeps 2 ms with connections open and
10 ms without.

Measured in QEMU (TCG, the test below, 2027-01-02):

| | 1 vCPU | 4 vCPUs |
| --- | --- | --- |
| one 512 KiB download alone | 42 KiB/s | 48 KiB/s |
| three at once, in all | 30 KiB/s | 39 KiB/s |
| loop asleep during 30 mixed connections | 67 % | 72 % |

Three clients are served at once, but together they go no faster than one.
So the ceiling is below the server: the kernel's TCP path, with at most
512 bytes per mailbox write, one write per stream per worker round (10 ms,
on a 100 Hz timer), and lwIP's 2 × MSS send buffer. That is for the
performance matrix (#626), not for the server.

## What the tests cover

`test_ws_engine.c` (37 139 checks, built with ASan and UBSan) covers:

- the defaults and the sample file;
- text round trips and about 60 rejected lines: unknown keys, duplicates,
  ranges, ports, addresses, exposure, TLS, certificate names, handlers and
  limits;
- 37 roots, allowed and refused;
- format headers and byte and size limits;
- IPC golden bytes, malformed records and every single-bit change;
- 20 000 random edits of the sample file;
- engine init, with missing adapters or a different ABI;
- handler registration;
- start, stop, a second start and stop requests;
- HTTPS without TLS;
- rollback when a port is busy, the credentials are missing, the root does
  not open, an adapter returns a bad handle or the arena is too small, and
  when a close fails;
- the exposure passed to `listen`, arena clearing and the status record;
- routes in text and IPC form, and 18 refused route lines;
- requests and their parameters;
- about 40 router cases, 24 of them refused paths;
- route binding: an undeclared extension, an absent handler, and the same
  configuration accepted once the second handler is registered;
- static exchanges: bytes equal, HEAD, 403, 404, too large, a file that
  shrinks, cancel, deadline, all jobs busy, not running;
- dynamic exchanges with 9 misbehaving handler modes and the handler's own
  refusals mapped to statuses. Every job a handler opens is closed exactly
  once.

The fakes count open handles, and every path checks that none are left.

`test_ws_server.c` (about 6 800 checks, most of them in the fake TLS
adapter's calls; ASan and UBSan) runs the real engine, parser, router and
static module with scripted clients. It covers:

- refused starts (engine stopped, arena too small), an idle turn that
  reports no progress;
- one request byte for byte, HEAD, an empty file, 404, 403 and 405;
- three slow clients at once, each moving every two turns (fairness);
- 503 with `Retry-After` when full, a silent client in the busy slot,
  clients that wait and are then served;
- 408 for silence and half a request, a client that leaves, 400, 431;
- a stalled reader cut at `send_timeout_ms`, a too slow reader cut by the
  rate limit, a reset mid-body; the server serves normally afterwards;
- a stop with transfers in flight, a restart, a failing listener;
- `accept_limit`;
- HTTPS (#619) with a scripted TLS adapter: handshake steps, refusal,
  stall, no session, close_notify, the busy slot, a stop mid-handshake,
  both listeners taking turns ([webserver-tls](webserver-tls.md#tests));
- 40 random clients (the seed is printed, and the test takes another one
  as its argument): every response exact or 503.

Every case checks that no socket, file or job is left open. The stall,
rate and no-cancel cases were confirmed by breaking the code on purpose:
the test then fails.

`tools/webserver_async_qemu_test.py` (target `webserver-async-test`, 1 and
4 vCPUs) runs `webserver serve` in QEMU. Every file must be the same as
Python's `http.server` sends from the same folder, fetched with urllib. It
also checks one large download alone and three at once (exact and
overlapping), 503 at once when full, half-request holders that reset or
get 408, silence (408), a reset mid-download, Ctrl+C mid-transfer (each
client has a prefix of the file), and 30 mixed connections with
`--stop-after` ending with 0 sockets, files and jobs open. Finally the
port that Ctrl+C stopped serves again. A client that stops reading
cannot be tested there: QEMU's user network takes the whole response
into the host socket's growing send buffer.

On hosts that can link 32-bit programs, `webserver_build_check.py` also runs
these tests as a 32-bit binary. The CI runner cannot, so there 32-bit is
checked by building the engine for i386 Ring 3, and by the byte-exact records
above.
