#ifndef KOS_WEB_TLS_SERVER_CONFIG_H
#define KOS_WEB_TLS_SERVER_CONFIG_H
/* TLS 1.3 server only: the web server's HTTPS (#619,
 * kernel/docs/webserver-tls.md), in protected user space. A profile of its
 * own, built into its own library (tools/kos_tls_lib.py --profile server):
 * the client profile of ipinfo and the browser (web_tls_config.h) keeps the
 * server role compiled out and does not change.
 *
 * Out: the client role, TLS 1.2 and DTLS, renegotiation, resumption (tickets,
 * session cache, PSK key exchange), 0-RTT early data (off upstream already),
 * client certificates (never requested), ALPN (HTTP/1.1 only), no
 * system socket library, filesystem or debug output. In: TLS 1.3 with
 * ephemeral (EC)DHE, its AEAD suites and the certificate types the pinned
 * release verifies. */
#undef MBEDTLS_SSL_CLI_C
#undef MBEDTLS_NET_C
#undef MBEDTLS_TIMING_C
#undef MBEDTLS_DEBUG_C
#undef MBEDTLS_SSL_ALPN
#undef MBEDTLS_SSL_CACHE_C
#undef MBEDTLS_SSL_CONTEXT_SERIALIZATION
#undef MBEDTLS_SSL_COOKIE_C
#undef MBEDTLS_SSL_DTLS_ANTI_REPLAY
#undef MBEDTLS_SSL_DTLS_CLIENT_PORT_REUSE
#undef MBEDTLS_SSL_DTLS_CONNECTION_ID
#undef MBEDTLS_SSL_DTLS_HELLO_VERIFY
#undef MBEDTLS_SSL_EARLY_DATA
#undef MBEDTLS_SSL_ENCRYPT_THEN_MAC
#undef MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#undef MBEDTLS_SSL_KEYING_MATERIAL_EXPORT
#undef MBEDTLS_SSL_MAX_FRAGMENT_LENGTH
#undef MBEDTLS_SSL_PROTO_DTLS
#undef MBEDTLS_SSL_PROTO_TLS1_2
#undef MBEDTLS_SSL_RENEGOTIATION
#undef MBEDTLS_SSL_SESSION_TICKETS
#undef MBEDTLS_SSL_TICKET_C
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_ENABLED
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#undef MBEDTLS_PKCS7_C
#undef MBEDTLS_X509_CREATE_C
#undef MBEDTLS_X509_CRL_PARSE_C
#undef MBEDTLS_X509_CRT_WRITE_C
#undef MBEDTLS_X509_CSR_PARSE_C
#undef MBEDTLS_X509_CSR_WRITE_C
/* Records a client sends can be the full 16 KiB; the server's own are at
 * most 8 KiB (the certificate chain goes in one message and must fit). */
#define MBEDTLS_SSL_OUT_CONTENT_LEN 8192
#endif
