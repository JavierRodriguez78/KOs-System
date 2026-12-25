# Mozilla CA certificates

Source: https://curl.se/ca/cacert-2026-12-03.pem (Mozilla's NSS root set,
extracted by the curl project)
SHA-256: e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12
License: MPL-2.0 (the file's header).

Unmodified. `tools/web_ca_bundle.py` checks its SHA-256, keeps its 113 roots
and writes the KCA1 bundle that /bin/ipinfo.uelf embeds (SHA-256
70b8cb7a8e4e6d8f6f5bb9f2c0681aad1580e33dc2f5ef0bdfda534c076ad19c, also
compiled into kernel/user/ipinfo_rdap.c).

To update: download a newer file from curl.se/ca, review the root changes,
update REVISION, SOURCE_SHA256, COUNT and BUNDLE_SHA256 in
tools/web_ca_bundle.py, the file name in kernel/cmake/CMakeLists.txt and the
digest in kernel/user/ipinfo_rdap.c.
