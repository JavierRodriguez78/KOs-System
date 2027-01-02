# Read-only static site (#617)

`webserver serve` publishes one content folder over HTTP/1.1: `.html`,
`.htm` and `.css` files, read only. It is the first service of the web
server epic (#613). It puts together:

- the listener of #615 ([tcp-server-listen](tcp-server-listen.md));
- the HTTP parser of #616;
- the engine, router and static module of #614 and #628
  ([webserver-engine](webserver-engine.md));
- a new kernel interface for the content root, described below.

```
webserver serve [ROOT] [loopback|lan|all] [PORT] [--https [--cert NAME]] [--stop-after N]
```

- **ROOT** defaults to `/home/users/<uid>/www`. It may be a folder inside
  the caller's own home or inside `/srv`.
- **Scope** defaults to loopback (127.0.0.1); lan and all are for root
  only and print a warning.
- **PORT** defaults to 8080 (8443 with `--https`).
- **--https** serves over TLS 1.3 instead of HTTP, with the certificate
  NAME (default `server`) of the protected store, which root fills with
  `webserver cert import`. See [webserver-tls](webserver-tls.md) (#619)
  and [webserver-certstore](webserver-certstore.md) (#620).
  The kernel has one server listener, so a run is HTTP or HTTPS.

The server answers three connections at once, and a fourth gets 503 while
they are busy (#618, the connection service in
[webserver-engine](webserver-engine.md#connection-service-618)).
Ctrl+C stops it, and the kernel then releases the listener and every file
handle. `--stop-after N` instead stops it cleanly after N connections and
reports that no socket, file or job is left open.

Whenever nothing is ready (no connection, no bytes yet), the loop sleeps
10 ms before it asks again. Polling without a pause kept the process
always runnable. The network service, which receives every packet, then
ran only rarely while it busy waited for the public address lookup (a DNS
answer, every 30 s while there is none), because its time slice was used
up. On one CPU no packet arrived for minutes: connections failed with no
answer, and the requests were also about ten times slower.

## What may be published

The kernel decides this, not the server. It gives the calls below only to
the verified `/bin/webserver.uelf` (the TcpWebServer role of #615):

- `FILE_OPEN(path, KOS_SC_OPEN_WEB_ROOT, 0)` opens a **root**. The path
  must be absolute and already canonical: no `.`, `..`, `//` or trailing
  `/`, and every component an acceptable name. It must be one of:
  - a folder strictly inside the caller's own home,
    `/home/users/<uid>/<dir>[/...]`;
  - a folder inside `/srv`, `/srv/<dir>[/...]`.

  So `/`, the system folders, `/etc`, other users' homes and the home
  itself are never a root. The configuration (`ws_config`) also refuses
  `/` and the system folders. There is no certificate or key store yet
  (#620); when there is, it will live outside these places.
- `FILE_OPEN(rel, KOS_SC_OPEN_WEB_FILE, root)` opens a **file** by a
  path relative to that root handle. The path must be `a/b/c.html`: at
  most 16 components, none empty, and a leaf ending in `.html`, `.htm` or
  `.css` (case ignored). Each component must be a valid VFAT long name
  and may not:
  - start with a dot;
  - end in a dot or a space;
  - contain `%`, `\`, `:` or `~` followed by a digit (8.3 aliases);
  - be a device name.

  Anything else is `E_ACCESS`, before the disk is read.
- `FILE_READ_AT` reads at most 4 KiB from an opened file. `FILE_CLOSE`
  releases a handle; the process exit releases them all.

The server never writes: there is no write mode for web handles, no
upload, no CGI and no directory listing.

## How the kernel resolves a name

FAT resolves names with case ignored and also by 8.3 alias. So with
string checks alone, `/index.htm` could reach `index.html`, and
`/data.css` could reach `data.cssx`. Instead, the kernel walks the path
itself, one directory at a time, under the filesystem lock
(`WebWalk` in `user_file_io.cpp`, with the rules of
`lib/web_root_policy.hpp`):

- A component names an entry only by its **exact long name**, byte for
  byte. An entry that has only an 8.3 name (such as the FAT root's
  `HOME`) matches that name with case ignored; it has no other name.
- In each directory, exactly one entry may match the way FAT's own
  resolver would (long or 8.3 name, case ignored). That one must be the
  exact match. So the file later read by path is the entry checked here.
  - Another spelling (an alias or another letter case) is `E_NOT_FOUND`.
  - Two candidates are `E_ACCESS`.
- Hidden, system and volume-label entries are `E_ACCESS`.
- Every component but the last must be a directory. The last must be a
  directory for a root and a regular file for a file (a folder is
  `E_IS_DIR`, served as 404).

At open, the kernel keeps the file's first cluster and size. Every read
walks the path again, checks that it reaches the same entry with the same
size, and reads in the same locked step. If the file was replaced,
renamed, grown or shrunk, the read fails with `E_IO`. The response then
ends short and the connection closes; no bytes of another file, or of a
half-written one, are sent. The router (`ws_router.c`) has already refused
dot segments, `\`, `%`, `:` and similar bytes, so the kernel rules are a
second barrier, not the only one.

## HTTP behaviour

| Request | Answer |
| --- | --- |
| `/`, `/sub/` | the folder's `index.html` (no listing; 404 if it has none) |
| `/page.html`, `/style.css` | 200, `text/html` or `text/css; charset=utf-8`, exact `Content-Length` |
| HEAD | the same head, no body |
| missing file or folder | 404 |
| `.txt`, `.php` or any other type; hidden, dot or system entries; a folder without `/` | 403 |
| `..`, `%2e%2e`, `%5c`, `\`, `//`, `C:`, double encoding, 8.3 aliases | 403, or 400 for what the parser refuses (`%2f`, `%00`, raw `\`) |
| other methods | 405 with `Allow: GET, HEAD` |
| file over `file_bytes_max` (4 MiB) | 403 |

Error bodies are fixed text such as `404 Not Found`, never a path or file
content.

## Tests

- `tools/tests/web_root_policy_test.cpp` (128 checks) covers:
  - allowed and refused roots (other homes, the home itself, numbers
    written another way, overflow, `..`, hidden, aliases, devices);
  - components and relative paths;
  - exact and loose matching;
  - attributes.
- `kernel/tests/webserver/test_ws_kos_fs.c` (75 checks) covers the file
  adapter against a fake kernel: names passed with their exact length,
  embedded NUL, length limits, error mapping, bounded reads, and the static
  module failing (never padding) when the file changes mid-response. It
  runs in `webserver_tests`.
- `tools/webserver_static_qemu_test.py` (target `webserver-static-test`,
  1 and 4 vCPU) boots the normal image with a site in
  `/home/users/0/www`, on an isolated e1000 link with the disk writable.
  It checks:
  - the site byte for byte: `/`, `/styles.css`, subfolders, a 20 KiB page,
    long and 8.3 names;
  - HEAD, and two clients at once;
  - 36 refused requests: missing files, types, aliases, letter case,
    hidden entries, traversal, encoded separators, NUL, double encoding,
    and methods;
  - refused roots: another home, the home itself, `/etc` and `/`;
  - a standard user cannot publish root's site;
  - nothing listens after Ctrl+C;
  - after power-off, every site file and the site's directory listing are
    unchanged (0 writes).

A file changing in the middle of a response is not reproduced in QEMU:
the single text console cannot change a file while the server runs in the
foreground. It is covered on the host by the adapter test, and by the
kernel check described above.
