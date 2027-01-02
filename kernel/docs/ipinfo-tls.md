# ipinfo's TLS: RDAP (#444) and the host's certificate (#445)

`ipinfo` asks who registered a domain and an address with RDAP (RFC 9082,
RFC 9083: WHOIS's JSON successor, over HTTPS) before WHOIS, and shows the
TLS certificate the target presents on port 443. It is the first use of TLS
in the normal image: on by default, with no build profile and no special
boot line beyond the entropy source TCP already needs.

```
root@kos:/# ipinfo example.com
...
Domain (RDAP rdap.verisign.com)
  Name:       example.com
  Handle:     2336799_DOMAIN_COM-VRSN
  Registrar:  RESERVED-Internet Assigned Numbers Authority
  Created:    1995-08-14
  Expires:    2027-08-13
  Status:     client delete prohibited, client transfer prohibited, ...
  NS:         elliott.ns.cloudflare.com, hera.ns.cloudflare.com
Network of 104.20.23.154 (RDAP rdap.arin.net)
  Name:       CLOUDFLARENET
  Holder:     Cloudflare, Inc.
  Range:      104.16.0.0/12
  ...
TLS time not verified: certificate dates were checked against the RTC,
  as KOs was booted without a trusted UTC reference (utc_reference=)
```

## Who does what

| Step | Where | What it may do |
|---|---|---|
| Choose the servers | kernel launcher (`net/ipinfo.cpp`, `net/rdap.cpp`) | The domain's TLD registry and the address's RIR, from IANA's bootstrap files (RFC 9224) pinned in `kernel/vendor/iana-rdap` and compiled into `src/net/rdap_bootstrap.inc` by `tools/rdap_bootstrap.py`. For an address, the RIR Team Cymru names for its prefix wins over its /8's (a RIR redirects queries about space it does not hold). |
| Resolve them | kernel launcher | The configured DNS server; a name that resolves to a private address is refused. |
| Grant them | kernel launcher (`sysapi.cpp`) | The applet gets the `TcpIpinfo` role and the (at most two) addresses: `UserProcessContext::ipinfo_servers`. |
| Connect | `user_syscall.cpp`, `tcp_ipv4::OpenMailboxIpinfo` | Only one of those addresses, only port 443, only through the gateway to a public address (`RdapEndpoint`, `net/web_egress.hpp`); the packet filter (`RdapPacket`) passes nothing else. |
| TLS, HTTP, JSON | Ring 3 applet `/bin/ipinfo.uelf` | TLS 1.3 to the chosen name, one `GET`, at most 96 KiB of answer, 20 s. |

The TLS code, the certificates and every byte the server sends stay in
Ring 3: the kernel never parses them. A fault there ends the applet.

`/bin/ipinfo.uelf` is a verified system image (`system_bin_manifest.inc`):
the kernel compares it with its own embedded copy before it runs, as for
`traceroute`. It is no longer an applet of `hello.c`.

## TLS

- **Library.** Mbed TLS 4.1.2 with TF-PSA-Crypto, the official release
  archive vendored in `kernel/vendor/mbedtls` and checked against its
  SHA-256 by `tools/kos_tls_lib.py` before it is unpacked. It is built
  freestanding (no libc, no 32-bit host libraries) with KOs's configuration
  (`user/web_tls_config.h`, `user/web_tls_psa_config.h`): TLS 1.3 client
  only, ephemeral key exchange, no tickets, no early data, no PSK. The
  adapter is the one of #166 (`user/web_tls.c`, [browser-tls.md](browser-tls.md)).
- **Never weaker.** No TLS 1.2, no plaintext: when TLS fails, ipinfo shows
  why and falls back to WHOIS (port 43, whose answers were never
  authenticated, as before).
- **Roots.** Mozilla's root store itself (NSS's `certdata.txt`, vendored
  in `kernel/vendor/mozilla-nss`), converted to KCA2 by
  `tools/mozilla_roots.py`, which checks the source's SHA-256 and the
  result's. KCA2 keeps Mozilla's restrictions that a PEM export drops: a
  root's "distrust after" date (certificates issued later under it are
  refused) and the name constraints NSS imposes on some roots
  ([browser-trust.md](browser-trust.md#mozillas-restrictions-kca2)). The
  applet embeds the KCA2 and checks it against the digest compiled into
  `user/ipinfo_rdap.c` before trusting any root.
- **Name.** The server's certificate must carry the name the launcher chose
  (SNI and subjectAltName); the chain must end in a bundled root.
- **Entropy.** As for TCP: `entropy=rdseed`, or `entropy=rdseed-vm` in a
  trusted VM. Without it ipinfo says so and shows WHOIS.

### Time

Certificates are valid between two dates, so their check needs the time.

- **With a trusted UTC reference** (#160: `utc_reference=` on the Multiboot
  line, [browser-utc.md](browser-utc.md)) the dates are checked strictly
  over its whole uncertainty window.
- **Without one** (the default image) the chain, the signatures and the name
  are still verified, and the dates are checked against the RTC widened by a
  day each way (the RTC may keep local time). An RTC before 2026 is not
  plausible and refuses TLS. The report then ends with
  `TLS time not verified`. This applies to ipinfo only: the browser keeps
  requiring trusted UTC.

## Answers

- HTTP/1.1, `Connection: close`, `Accept: application/rdap+json`; plain or
  chunked bodies, no compression. A redirect is not followed (its target is
  not a server the kernel granted): WHOIS is shown instead.
- The JSON parser (`user/rdap_json.c`) is strict and bounded: 6144 tokens,
  24 levels, fixed buffers, no allocation. It reads `objectClassName`,
  `handle`, `ldhName`/`name`, `status`, `events` (registration, last
  changed, expiration), `cidr0_cidrs` or `startAddress`/`endAddress`,
  `country`, `type`, `nameservers`, and the entities' vCards: the
  registrant's `fn`/`org`, the registrar's `fn` and the abuse contact's
  `email`. `errorCode` 404 (or HTTP 404) is "no record".
- WHOIS is still asked by the launcher, before the applet starts, so it is
  ready when RDAP gives nothing. A TLD with no RDAP server in IANA's
  bootstrap (`.es`, `.de`, `.io`...) shows WHOIS only.

## The host's certificate (#445)

```
TLS certificate of www.example.org (104.20.26.136:443, TLSv1.3, TLS1-3-CHACHA20-POLY1305-SHA256)
  Verdict:    valid
  Subject:    CN=example.org
  Issuer:     C=US, O=SSL Corporation, CN=Cloudflare TLS Issuing ECC CA 3
  Serial:     2C:6C:7A:46:5B:9B:2B:87:4A:A4:F7:41:4C:C6:88:C8
  Valid:      2026-11-24 23:09:04 UTC to 2027-02-22 23:13:07 UTC (59 days left)
  Names:      example.org, *.example.org
              www.example.org is among them
  Key:        EC P-256
  Chain:
    0 CN=example.org  (this host)
    1 C=US, O=SSL Corporation, CN=Cloudflare TLS Issuing ECC CA 3
    2 C=US, O=SSL Corporation, CN=SSL.com TLS Transit ECC CA R2
    3 C=US, O=SSL Corporation, CN=SSL.com TLS ECC Root CA 2022  (bundled root)
```

- **Where.** Port 443 of the target's first address, which the launcher
  resolved and validated (not private, loopback or reserved): it is the third
  address the kernel lets the applet reach (`ipinfo_servers[2]`).
- **A handshake only.** `kos_tls_begin_inspect` (`user/web_tls.c`) completes
  the TLS 1.3 handshake whatever the verdict (`MBEDTLS_SSL_VERIFY_OPTIONAL`),
  hands every certificate of the chain to `cert_report_add`
  (`user/cert_report.c`) as it is verified, and refuses `kos_tls_read` and
  `kos_tls_write`: nothing is sent after the handshake, and the stream is
  dropped. The browser and RDAP keep requiring a verified peer.
- **The verdict** is Mbed TLS's chain verification against the bundled roots,
  with the name asked (SNI and subjectAltName, wildcards included; an
  address's IP SAN, without SNI), plus KOs's date check: strict over trusted
  UTC, the RTC widened by a day otherwise (`TLS time not verified`), and with
  no plausible clock at all the dates are not checked and the report says so.
  A successful chain/name check with RTC only is labelled provisional; without
  usable time it is labelled not verified, never an unconditional valid verdict.
  Mozilla's restrictions on the root come on top: a certificate issued after
  its root's distrust date shows "issued after Mozilla stopped trusting its
  root" (and a `Root:` line with the date), a name outside the subtrees NSS
  imposes on the root "a name its root may not certify".
- **Text from the network** (names, serials) is shown as printable ASCII
  only; names are formatted by KOs (common attributes by name), not by
  Mbed TLS's `snprintf`-based helpers.
- **Limits.** TLS 1.3 only: a TLS 1.2-only host gets "does not offer TLS
  1.3". No revocation (OCSP, CRL) and no Certificate Transparency checks. At
  most six certificates of a chain are listed.

## Maintenance

The Mbed TLS maintainers announced (8 October 2026) that TLS/X.509
maintenance of the 4.x series could end in **April 2027** unless successors
take over; TF-PSA-Crypto is expected to continue. KOs ships it in the normal
image for ipinfo anyway (a decision of 2026-12-25), with this exposure kept
small: one client, TLS 1.3 only, to the registries' servers alone, in an
unprivileged process. Since #619 the web server also uses the same release as
a TLS 1.3 server (its own profile and library, [webserver-tls](webserver-tls.md)):
an advisory for the TLS 1.3 server side concerns it too. Before April 2027, check the maintenance status and the
[security advisories](https://mbed-tls.readthedocs.io/en/latest/security-advisories/);
replace the release (`kernel/vendor/mbedtls/UPSTREAM.md`) or the library if
it is no longer maintained.

The roots and the bootstrap files age too: update them from reviewed
downloads (`kernel/vendor/mozilla-nss/UPSTREAM.md`,
`kernel/vendor/iana-rdap/UPSTREAM.md`), changing the pinned digests in the
tools named there. Nothing is downloaded during a build.

## Tests

- `net_tests` (host): server choice and the plan inside the report
  (`tests/net/test_dns_message.cpp`), the JSON and HTTP parsers with every
  prefix of an answer (`tests/net/test_rdap_json.c`), and the bootstrap
  table against the pinned files.
- `tools/tests/portcheck_policy_test.cpp`: `RdapEndpoint` and the
  `TcpIpinfo` grant.
- `tools/ipinfo_cert_host_test.py MBEDTLS_ARCHIVE` (host, offline, in the TLS
  CI job): the inspection mode and the certificate report against local
  TLS 1.3 servers with laboratory certificates (valid, wrong name, expired,
  self-signed, an address without SNI, no clock); that no application data
  is sent; Mozilla's restrictions of KCA2 (distrust date, name constraints,
  malformed rules), inspected and in a strict handshake; the vendored root
  store against its pinned KCA2; `--internet` adds www.example.org.
- `tools/ipinfo_rdap_test.py ISO DISK` (needs Internet, not in CI): boots
  the normal image under QEMU's user network and checks the answers of
  Verisign, ARIN and RIPE, WHOIS for `.es`, and the certificates of
  www.example.org, 8.8.8.8 (no SNI), an expired one (expired-ecc-dv.ssl.com)
  and a TLS 1.2-only host.
