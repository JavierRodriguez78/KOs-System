# Mozilla's root store (NSS certdata.txt)

Source: https://hg-edge.mozilla.org/projects/nss/raw-file/019b24a872d10bb0cb7b0a7fd38b1b76b31390fc/lib/ckfw/builtins/certdata.txt
(NSS builtins 2.96, revision 019b24a872d1, "Bug 2101640 - Remove NetLock
Arany (Class Gold) Főtanúsítvány")
SHA-256: 7feb7e5999cbe4a2d528ecfcc851f4e21f39ed86ea3f93bc1b0c149093944b3a
License: MPL-2.0 (the file's header).

Unmodified. `tools/mozilla_roots.py` checks its SHA-256, keeps the 112 roots
Mozilla trusts for TLS servers with their distrust dates, adds the name
constraints NSS imposes (lib/certdb/genname.c at the same revision), and
writes the KCA2 bundle that /bin/ipinfo.uelf embeds (SHA-256
b559e073abad68f9e77915d0d93a3c042baab1079e2bb5a53862bab64b64f7e9, also
compiled into kernel/user/ipinfo_rdap.c).

To update: see "Mozilla's restrictions (KCA2)" in kernel/docs/browser-trust.md.
