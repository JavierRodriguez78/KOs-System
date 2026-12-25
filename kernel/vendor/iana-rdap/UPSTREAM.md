# IANA RDAP bootstrap files (RFC 9224)

Source: https://data.iana.org/rdap/dns.json (publication 2026-12-02T20:00:03Z)
        https://data.iana.org/rdap/ipv4.json (publication 2019-06-07T19:00:02Z)
SHA-256: dns.json  18cbb40fc575062599a4be8e1fdecd84717cf512cab3b31dfdc785023020926c
         ipv4.json f6ad30d1ebbd16fed6121e1eb54ae7db86edbf5e425345a040aa7893b0447d78
License: IANA registry data, public.

Unmodified. `tools/rdap_bootstrap.py` checks both digests and writes
kernel/src/net/rdap_bootstrap.inc: the only RDAP servers ipinfo may ask
(kernel/docs/ipinfo-tls.md). `net_tests` checks that the table matches.

To update: download both files, review the server changes, update the
digests in tools/rdap_bootstrap.py, and regenerate:
    python3 tools/rdap_bootstrap.py kernel/vendor/iana-rdap kernel/src/net/rdap_bootstrap.inc
