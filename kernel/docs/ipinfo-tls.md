# ipinfo's RDAP over TLS (#444)

`ipinfo` asks who registered a domain and an address with RDAP (RFC 9082,
RFC 9083: WHOIS's JSON successor, over HTTPS) before WHOIS. It is the first
use of TLS in the normal image: on by default, with no build profile and no
special boot line beyond the entropy source TCP already needs.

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
RDAP time not verified: certificate dates were checked against the RTC,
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
- **Roots.** Mozilla's CA set as curl publishes it (`cacert-2026-12-03.pem`,
  vendored in `kernel/vendor/cacert`), converted to KCA1 by
  `tools/web_ca_bundle.py`, which checks the PEM's SHA-256 and the result's.
  The applet embeds the KCA1 and checks it against the digest compiled into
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
  `RDAP time not verified`. This applies to ipinfo only: the browser keeps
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

## Maintenance

The Mbed TLS maintainers announced (8 October 2026) that TLS/X.509
maintenance of the 4.x series could end in **April 2027** unless successors
take over; TF-PSA-Crypto is expected to continue. KOs ships it in the normal
image for ipinfo anyway (a decision of 2026-12-25), with this exposure kept
small: one client, TLS 1.3 only, to the registries' servers alone, in an
unprivileged process. Before April 2027, check the maintenance status and the
[security advisories](https://mbed-tls.readthedocs.io/en/latest/security-advisories/);
replace the release (`kernel/vendor/mbedtls/UPSTREAM.md`) or the library if
it is no longer maintained.

The roots and the bootstrap files age too: update them from reviewed
downloads (`kernel/vendor/cacert/UPSTREAM.md`,
`kernel/vendor/iana-rdap/UPSTREAM.md`), changing the pinned digests in the
tools named there. Nothing is downloaded during a build.

## Tests

- `net_tests` (host): server choice and the plan inside the report
  (`tests/net/test_dns_message.cpp`), the JSON and HTTP parsers with every
  prefix of an answer (`tests/net/test_rdap_json.c`), and the bootstrap
  table against the pinned files.
- `tools/tests/portcheck_policy_test.cpp`: `RdapEndpoint` and the
  `TcpIpinfo` grant.
- `tools/ipinfo_rdap_test.py ISO DISK` (needs Internet, not in CI): boots
  the normal image under QEMU's user network and checks the answers of
  Verisign, ARIN and RIPE, and WHOIS for `.es`.
