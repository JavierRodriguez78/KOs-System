# X.509 server identity and CA bundle (#168)

This extends the isolated TLS laboratory (#166). The normal image embeds the
pinned KCA2 store, described below, in the protected ipinfo executable
(#444, #445) and in KOs Browser for its
[read-only HTTPS navigation](browser-https.md) (#171).

## Server identity

The reference identity comes from the requested URL host, never from a DNS
response or the peer certificate. The client accepts bounded canonical ASCII
DNS names and canonical dotted-decimal IPv4 literals (the transport is IPv4).
International names must first be normalized to ASCII A-labels by the URL
layer; raw Unicode, malformed names and IPv6 are rejected by this prototype.
For DNS, Mbed TLS checks the expected hostname and sends SNI. The verification
callback additionally requires a dNSName SAN at depth zero; the library's
matching and existing failure flags are never overridden. No CN fallback.
A wildcard covers one complete leftmost label, not multiple labels. For a
literal IPv4 host the client explicitly omits SNI and the mandatory callback
requires a four-byte iPAddress SAN equal to the reference address. A DNS SAN
containing a dotted decimal string cannot authorize an IP connection.
No leaf callback means no successful handshake.

Chain signatures, usages and path checks stay in Mbed TLS. The existing
trusted UTC uncertainty interval must fit within all certificates in the
verified path. No insecure override, fetched roots, AIA downloading,
plaintext fallback or TLS 1.2 fallback. See [RFC 9525](https://www.rfc-editor.org/rfc/rfc9525.html).

## Versioned trust input

The pinned candidate is Mozilla's public CA data converted by curl, snapshot
2026-12-03, 113 certificates. Source and license:
[CA Extract](https://curl.se/docs/caextract.html), MPL-2.0 for the converted
Mozilla data. Neither the original PEM nor converted data is vendored or
included in ordinary KOs builds. The official dated URL and source SHA-256
are pinned in [web_ca_bundle.py](../../tools/web_ca_bundle.py).
The conversion rechecks the count, duplicate entries and size, producing
120,426 bytes with SHA-256
`70b8cb7a8e4e6d8f6f5bb9f2c0681aad1580e33dc2f5ef0bdfda534c076ad19c`.

KCA1 is a bounded format: 4-byte magic/version, 4-byte little-endian count
(1–256), then exactly count pairs of 4-byte little-endian DER length and
certificate bytes (1–16,384 bytes each; total <=256 KiB; no trailing data).
The loader computes SHA-256 with PSA before parsing. The expected digest
must come from authenticated, reviewed release configuration, not the
network, a neighboring checksum file or an untrusted program argument.
Every root is parsed as a self-issued CA with appropriate signing usage,
and any failure rejects the entire bundle. Failed setup cannot initiate a
handshake; caller frees all allocated state. The original single DER API
remains explicitly for test roots; a laboratory root is never added to KCA1.

```sh
curl -fL -o /tmp/cacert.pem https://curl.se/ca/cacert-2026-12-03.pem
python3 -B tools/web_ca_bundle.py /tmp/cacert.pem /tmp/cacert.kca
```

Updates are offline and release-bound: maintainers review the new dated
source, upstream digest, trust metadata and version, regenerate and pin the
new output digest, test the entire store, then package the immutable digest
in the trusted application/release. The converter replaces its output only
after successful verification and writes a complete temporary file before
atomic host-side rename. No automatic guest CA importer, arbitrary
administrative trust override, or in-place mutable store is exposed.
An authenticated KOs release installation/update mechanism must become
available before public trust distribution; do not treat a bare hash on a
download server as a signature or authorization to roll back trust.

**Public HTTPS remains disabled.** Curl explicitly notes that Mozilla
browser-specific name constraints and other restrictions are not preserved
in the extracted PEM. This snapshot is a reproducible candidate used only
for parsing and proving that unrelated laboratory CA chains are rejected.
Do not promote it to unrestricted browser trust without incorporating and
verifying Mozilla's complete applicable trust/distrust metadata or adopting
a separately reviewed constrained trust policy. Its update date is not a
claim of continued certificate validity. The TLS port's upstream maintenance
must also be verified before an Internet-facing release.

## Mozilla's restrictions (KCA2)

curl's PEM export, used above, keeps Mozilla's roots but drops the
restrictions Mozilla places on some of them. KOs's products (ipinfo, and the
browser when it opens public HTTPS, #171) therefore use Mozilla's root store
itself: NSS's `certdata.txt`, vendored in `kernel/vendor/mozilla-nss` at one
Mercurial revision, pinned by SHA-256 in
[mozilla_roots.py](../../tools/mozilla_roots.py). The converter keeps the
roots whose trust record says `CKA_TRUST_SERVER_AUTH CKT_NSS_TRUSTED_DELEGATOR`
(checked against the exact DER issuer and serial in the trust record and
subject in the certificate metadata, with both source and output pinned by
SHA-256) and writes KCA2,
which carries after every root a length and its rules:

| Tag | Rule | Source |
| --- | --- | --- |
| 1 | Server distrust after (UTCTime): a leaf whose notBefore is later is refused | `CKA_NSS_SERVER_DISTRUST_AFTER` |
| 2 | Permitted DNS subtree: every dNSName SAN of the leaf must fall within one | NSS's `builtInNameConstraints`, `lib/certdb/genname.c` |

`web_tls.c` reads KCA1 and KCA2; any unknown tag or malformed rule rejects
the whole bundle. The rules apply to the root the verified chain ends at,
on the leaf, as NSS does: the distrust date against the leaf's notBefore,
the subtrees against its DNS names (".tr" covers names under tr; a name
without a leading dot covers itself and its subdomains; IP addresses are
not constrained by DNS subtrees). A failure adds `KOS_TLS_BADCERT_DISTRUSTED`
or `KOS_TLS_BADCERT_NAME_CONSTRAINT` to the leaf's verification flags, so a
strict handshake fails as with Mbed TLS's own flags.

At the pinned revision (NSS builtins 2.96), 112 roots: four with a distrust
date (Izenpe.com, DigiCert Trusted Root G4, emSign Root CA - G1,
Firmaprofesional CIF A62634068) and one name-constrained root (TUBITAK Kamu
SM, `.tr`). ANSSI's constraint stays in the converter though its root has left
the store. Mozilla applies other policies outside NSS (OneCRL and CRLite
revocation, Certificate Transparency in Firefox); KOs does not.

To update: download `certdata.txt` and `genname.c` at a newer revision of
`https://hg.mozilla.org/projects/nss`, review the root changes and the
constraints table, and update `REVISION`, `SOURCE_SHA256`, `COUNT`,
`IMPOSED_NAME_CONSTRAINTS` and `BUNDLE_SHA256` in `tools/mozilla_roots.py`,
then the digest in `kernel/user/ipinfo_rdap.c`.

## Revocation, HSTS and initial trust

The current laboratory does not implement OCSP or CRL checking, certificate
transparency, HSTS persistence/preload or network-based CA updates. It
does not claim the same assurance as a modern production browser. TLS never
turns into HTTP on error; HTTPS navigation, resource policy and HSTS belong
to later integration. Initial trusted roots come only from an authenticated
release, not a page or peer. No UI can ignore certificate failures.

## Tests

```sh
python3 -B tools/web_ca_test.py /path/to/mbedtls-4.1.2.tar.bz2 /path/to/cacert.pem
# Build the ELF32 and the opt-in ISO as described in browser-tls.md.
unshare --user --map-root-user --net bash -ec '
 ip link set lo up
 export KOS_QEMU_ACCEL=tcg
 python3 -B tools/web_tls_qemu_test.py /tmp/kos-tls-kernel/mykernel.iso /tmp/kos-tls-kernel/images/kos-seed.img /tmp/tls.uelf trust /path/to/cacert.pem
'
```

Host cases use an independent SSL server and fresh, disposable PKI: valid
chain, foreign CA, wrong name, missing intermediate, CN-only, wrong EKU,
expired/future leaf, IP SAN success and mismatch, DNS-as-IP refusal and
wildcard boundaries. The root loader checks a multi-root lab bundle,
wrong digest, modified data, malformed trailing bytes and non-CA input.
The official snapshot is parsed independently, with rejection of the
laboratory peer. Guest-specific checks exercise the chain, CN-only and IP
SAN policy and the approved public-bundle parser without connecting it to
any peer. Both the original TLS regression and these new tests are CI gates.

## Local evidence (2026-12-22)

Base TLS commit `6d3e5b2c353286f4afe1267647083fe2f4808874`
(PR #400, not yet integrated when testing), with the read-only ISO fixture
permission fix. Native protected ELF32: 237,812 bytes, no unresolved symbols,
SHA-256 `8fd0419fbc515d7d2781d58ea00ccc3a855a34f35386e565974759c8ac85e173`.
The original nine host TLS regressions and 20 new certificate/root-policy
checks passed. The guest uses a disposable QEMU TCG image, without external
network access:

| Case | 1 vCPU | 4 vCPU |
| --- | --- | --- |
| Valid root/intermediate/leaf chain | PASS | PASS |
| Correct CN but no SAN | PASS (denied) | PASS (denied) |
| Exact IPv4 SAN, no SNI | PASS | PASS |
| Wrong IPv4 SAN | PASS (denied) | PASS (denied) |
| Missing intermediate | PASS (denied) | PASS (denied) |
| Approved 113-root candidate parsed without a peer | PASS | PASS |
| Modified bundle with pinned digest | PASS (denied) | PASS (denied) |

No system trust store, browser network permission or public Internet
validation is implied by these results.
