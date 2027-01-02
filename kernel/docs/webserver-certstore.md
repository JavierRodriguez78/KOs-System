# The protected certificate store (#620)

The web server's HTTPS ([webserver-tls](webserver-tls.md)) takes its
certificate and private key from a store that only the kernel can read. The
administrator puts credentials there with `webserver cert import`. Ordinary
file access can never reach them: not other programs, not root's own
programs, not the desktop. If KOs cannot keep the key isolated, HTTPS stays
off.

```
webserver cert import NAME CERT KEY     (root) check CERT and KEY, then store them as NAME
webserver cert remove NAME              (root)
webserver cert list                     (root) names, hosts and end dates; never a key
webserver serve ... --https [--cert NAME]   (root) serve with NAME (default "server")
```

NAME is 1 to 16 characters from a-z, 0-9, `-` and `_`.

## Where the credentials live

Each credential is one record, `/etc/tls/NAME.kcs`, on the system volume:

- a head (`kos/cert_store.h`: magic, version, lengths, a checksum, the
  import time);
- the chain exactly as imported (PEM or DER, leaf first);
- the key exactly as imported (PEM or DER, unencrypted PKCS#8 or SEC1/PKCS#1).

FAT has no permissions, so the protection is the kernel's:

| path | what stops it |
| --- | --- |
| Ring 3 `FILE_OPEN` (cat, cp, ls, any program, root included, even with the admin read grant) | `user_file_io.cpp` refuses `/etc/tls` and everything in it, as it refuses `/etc/users.cfg` |
| Ring 3 mkdir, rename, remove | only inside the caller's own home |
| the web server's content root | only a home or `/srv` (`web_root_policy`), and the configuration refuses `/etc` |
| the desktop's file browser | does not list `/etc/tls`, will not open it, so it cannot copy, rename or delete it |
| the kernel IDE | will not open a file there |
| the legacy C API (`sys_readfile`, `sys_writefile`, `sys_enumdir`, ...) | refuses the folder |

The folder exists only once something has been imported. It is not in the
distributed image, and the image builder puts nothing there.

**Not protected.** Anything that reads the disk without KOs running can read
the records: another OS, the disk image file, a backup. It is the same limit
as `/etc/users.cfg`, because KOs has no sealed storage to encrypt against
(no TPM, no passphrase at boot). A boot in legacy execution mode runs
programs inside the kernel's memory. The store then refuses every request,
so HTTPS does not start, but such a program could still read the disk
itself. Keep the system volume as private as the key.

## Who may ask for what

`KOS_SC_CERT_STORE` (119) serves one program, the verified
`/bin/webserver.uelf`, and only for what its launch authorized. When root
types a `webserver` command in the foreground (not legacy mode, no output
redirection), the trusted shell reads the same words the program will read.
It records one grant in the process's context: the operation and the one
name.

| typed by root | grant | the program may |
| --- | --- | --- |
| `webserver cert import NAME CERT KEY` | import NAME | stage, commit or abort a record for NAME |
| `webserver cert remove NAME` | remove NAME | remove NAME |
| `webserver cert list` | list | list names; read each record's head and chain, never the key |
| `webserver serve ... --https [--cert NAME]` | load NAME | read NAME whole (the key too), and its checksum |

Anything else gets `E_ACCESS`:

- another program, or this one started any other way;
- a standard user;
- another name, or another operation.

The program's own code decides nothing here. A standard user who runs
`cert import` passes the certificate checks, and then the kernel refuses
the store. The QEMU test relies on exactly that.

## Import

`webserver cert import NAME CERT KEY` reads the two files the caller
gives. Then it checks them with the same TLS adapter and the same code that
`serve` uses (`ws_kos_tls.c`):

| refused when | message |
| --- | --- |
| a file is missing, unreadable or empty | `CERT: no such file` / `empty` |
| the chain does not parse | the certificate chain does not parse |
| the leaf is a CA, lacks digitalSignature, or its EKU excludes serverAuth | the certificate is not for a TLS server |
| the leaf has no DNS name or address in subjectAltName | the certificate names no host |
| a certificate is not issued by the next one | the chain is not in order |
| with trusted UTC: a certificate of the chain is expired or not yet valid | a certificate of the chain has expired (and its end date) |
| the key does not parse or is encrypted | the private key does not parse |
| RSA under 2048 bits, a curve TLS 1.3 cannot use | the key type or size is not accepted |
| the key is not the leaf's | the private key does not match the certificate |

**Names.** Clients match the host name only against subjectAltName. So a
certificate that names no host would fail in every browser, and it is
refused. The names are printed on import, on `list` and when the server
starts.

**Dates.** They are checked only against UTC that the kernel trusts
(`KOS_SC_TRUSTED_UTC`: the RTC confirmed by a boot reference). Without it,
import and serve go ahead. They then warn: `the clock is not trusted: dates
not checked`. A certificate that expires within 30 days gets a warning too.

**Issuers.** There is no public CA and no ACME. Certificates come from
outside, or from your own laboratory CA. Clients must trust that CA
themselves: KOs installs no exception anywhere.

When the checks pass:

1. The program builds the record and sends it to the kernel in 2 KiB pieces.
   The kernel writes them to `NAME.new`, in order.
2. COMMIT reads `NAME.new` back and checks its head, lengths and checksum.
   A bad record is deleted and refused.
3. The current `NAME.kcs`, if there is one, is renamed to `NAME.old`, and
   `NAME.new` is renamed to `NAME.kcs`.
4. The kernel reads the new `NAME.kcs` back. If it did not land whole, it is
   deleted and `NAME.old` is put back. Otherwise `NAME.old` is deleted.

A failure at any step leaves the previous record in use, and a later import
works normally. If the machine stops between two renames, `NAME.kcs` is
missing while `NAME.old` is there. The next read or import puts `NAME.old`
back. `tests/webserver/test_cert_store.cpp` fails every step of a
replacement, and stops the machine at every step, to check both.

The key passes through:

- the program's buffer, wiped after the import;
- the kernel's heap buffers, wiped and freed in the same call;
- the adapter's buffers, wiped once parsed.

It is never printed, never in argv, never in the journal. The key file
itself stays where the administrator put it, and the import says
`KEY is no longer needed: delete it`.

## Serving and reload

`webserver serve --https --cert NAME` reads NAME through the load grant,
and the adapter checks it as on import. A missing, damaged or refused
credential means nothing is served:

```
webserver: no HTTPS with certificate lab:
webserver: no such certificate in the store
webserver: root adds it: webserver cert import lab CERT KEY
webserver: nothing is served
```

While serving, the program asks the store every 2 s for NAME's checksum.
When NAME is replaced:

- **The new record passes the checks.** `ws_engine_reload_credentials` opens
  it, and new connections get the new certificate. Connections already open
  finish on the old one. The adapter holds two credential sets and frees the
  old set after its last session ends.
- **The new record fails the checks.** The server goes on with the old
  certificate. This can happen because `serve` checks the dates again, for
  example.
- **NAME is removed.** The server keeps the certificate it has until it
  stops.

```
webserver: certificate lab replaced: new connections use it
webserver: for kos.test, 127.0.0.1; valid until 2027-01-03
```

## Tests

- **`kernel/tests/webserver/test_cert_store.cpp`** (in `webserver_tests`).
  The record logic on a fake disk covers:
  - import and replacement, at the largest record;
  - a failure at every step of a replacement: the old record is back in
    place, and the next import works;
  - a crash at every step: a whole record survives, the old or the new one;
  - bytes damaged on the way, a damaged live record, and every malformed
    head;
  - staging order, names and listing.

  Deliberate mutations are caught: no rollback, no read-back, no recovery,
  no checksum check, staging out of order.
- **`test_ws_engine.c`**: reload refused while stopped or without HTTPS. A
  failed reload keeps the handle in use; a successful one closes the old
  handle.
- **`tools/webserver_tls_host_test.py`** (real Mbed TLS with the server
  profile):
  - refused: no host named, expired, not yet valid;
  - served without trusted time;
  - reload while serving: new connections get the new certificate, a 512 KiB
    download in flight finishes exactly on the old one, and a refused
    replacement keeps the current certificate;
  - nothing is left open.
- **`tools/webserver_certstore_qemu_test.py`** (target
  `webserver-certstore-test`; CI: lan-console). It boots with trusted UTC and
  RDSEED, with ephemeral OpenSSL credentials. On the text console (1 and 4
  vCPU) it checks every acceptance case of the issue:
  - **import:** a valid pair is imported and served, verified by the client;
  - **refused:** another certificate's key, a malformed chain, a missing
    chain, an empty chain, no host named, expired;
  - **HTTPS with no credential:** refused, and nothing answers;
  - **access:** root's cat, ls, tree, mv and rm cannot reach the store, and a standard
    user is refused by the kernel;
  - **replacement:** the new certificate is served; a failed replacement
    leaves the current one intact;
  - **removal:** a name is removed from the store;
  - **keys:** no key byte in any response or on screen;
  - **the disk afterwards:** `lab.kcs` only.

  In the graphical console, with two terminal tabs, it checks a replacement
  while serving and a refused replacement while serving.
