#ifndef KOS_WS_TLS_HOST_PSA_CONFIG_H
#define KOS_WS_TLS_HOST_PSA_CONFIG_H
/* Host build of the web server's TLS (tools/webserver_tls_host_test.py):
 * the library's defaults, except that entropy comes only from the platform
 * driver, as in KOs (kernel/user/web_tls_psa_config.h), so the test can
 * make it fail. The driver is tools/tests/ws_tls_host_server.c. */
#undef MBEDTLS_PSA_BUILTIN_GET_ENTROPY
#define MBEDTLS_PSA_DRIVER_GET_ENTROPY
#endif
