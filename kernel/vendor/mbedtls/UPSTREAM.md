# Mbed TLS release archive

Source: https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-4.1.2
File: mbedtls-4.1.2.tar.bz2 (the official release archive, with TF-PSA-Crypto
and the generated files)
SHA-256: 392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126
License: Apache-2.0 OR GPL-2.0-or-later; KOs uses it under Apache-2.0 (LICENSE).

The archive is unmodified. `tools/kos_tls_lib.py` checks its SHA-256, unpacks
it into the build tree and compiles it freestanding with KOs's configuration
(kernel/user/web_tls_config.h, web_tls_psa_config.h) for /bin/ipinfo.uelf
(kernel/docs/ipinfo-tls.md) and the browser. With `--profile server` it builds
a second library from the same archive, the TLS 1.3 server profile
(kernel/user/web_tls_server_config.h) for /bin/webserver.uelf's HTTPS
(kernel/docs/webserver-tls.md). Nothing is downloaded during a build.

Maintenance: TLS/X.509 maintenance of 4.x may end in April 2027 (see
kernel/docs/ipinfo-tls.md#maintenance). To upgrade, download a reviewed
release, replace the archive, update VERSION and SHA256 in tools/kos_tls_lib.py
and the archive name in kernel/cmake/CMakeLists.txt, then rerun net_tests,
tools/ipinfo_rdap_test.py, tools/webserver_tls_host_test.py and the
webserver-tls-test target (the server profile).
