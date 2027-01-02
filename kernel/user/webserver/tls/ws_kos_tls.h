/* TLS adapter of the web server engine (#619, kernel/docs/webserver-tls.md):
 * ws_tls_ops over the pinned Mbed TLS, in its server profile
 * (kernel/user/web_tls_server_config.h, tools/kos_tls_lib.py --profile server).
 *
 * Kept apart from the engine and the platform adapters on purpose: they
 * build freestanding for i386 and x86-64 with no outside symbols
 * (tools/webserver_build_check.py); this file links Mbed TLS and is built
 * with its flags. This header shows no Mbed TLS type, so the program that
 * uses it compiles with its own flags.
 *
 * What it does:
 *  - credentials: asks its source for the certificate chain (PEM or DER,
 *    leaf first) and the private key by name, parses and checks them (the
 *    key matches the leaf, the leaf is a server certificate, the chain is in
 *    order, RSA keys of 2048 bits or more) and wipes the key bytes it was
 *    given. PSA crypto starts with the first credentials: without trusted
 *    entropy they fail, so HTTPS never starts;
 *  - sessions: TLS 1.3 only, ephemeral (EC)DHE, no resumption, no early
 *    data, no client certificates; non-blocking over the net adapter it was
 *    given (ws_net_ops), each session on its socket. At most
 *    WS_KOS_TLS_SESSIONS at once, their buffers from a fixed heap.
 *
 * One instance per program (Mbed TLS's heap and PSA state are global):
 * every ws_tls_ops call ignores its ctx. */
#ifndef KOS_WS_KOS_TLS_H
#define KOS_WS_KOS_TLS_H

#include "../ws_engine.h"

enum {
    WS_KOS_TLS_SESSIONS = 4,                /* the kernel's stream slots of the role */
    WS_KOS_TLS_CERT_MAX = 16384,            /* bytes of a certificate chain file */
    WS_KOS_TLS_KEY_MAX = 8192               /* bytes of a private key file */
};

/* Why the last credentials or session failed, for the log. */
enum ws_kos_tls_reason {
    WS_KOS_TLS_OK = 0,
    WS_KOS_TLS_NOT_SET_UP,          /* ws_kos_tls_setup not called */
    WS_KOS_TLS_NO_ENTROPY,          /* PSA crypto could not start: no trusted entropy */
    WS_KOS_TLS_NO_CREDENTIALS,      /* the source has no such certificate or key */
    WS_KOS_TLS_BAD_CERTIFICATE,     /* the chain does not parse */
    WS_KOS_TLS_NOT_SERVER,          /* the leaf is a CA, or its key usages exclude a TLS server */
    WS_KOS_TLS_CHAIN_ORDER,         /* a certificate is not issued by the next one */
    WS_KOS_TLS_BAD_KEY,             /* the key does not parse (or is encrypted) */
    WS_KOS_TLS_WEAK_KEY,            /* RSA under 2048 bits, or a key type TLS 1.3 cannot use */
    WS_KOS_TLS_KEY_MISMATCH,        /* the key is not the leaf's */
    WS_KOS_TLS_NO_MEMORY,           /* the TLS heap is exhausted */
    WS_KOS_TLS_SETUP_FAILED         /* the library refused the configuration */
};

/* Where certificate and key bytes come from. load copies the chain and the
 * key of `name` into the buffers and gives their lengths; WS_OK or a
 * negative result (WS_E_NOT_FOUND when there is no such name). The adapter
 * wipes both buffers once parsed. */
typedef struct ws_kos_tls_source {
    int32_t (*load)(void* ctx, const char* name, uint8_t* cert, uint32_t cert_cap, uint32_t* cert_len,
                    uint8_t* key, uint32_t key_cap, uint32_t* key_len);
    void* ctx;
} ws_kos_tls_source;

/* Sets up the adapter: the sockets (the same net adapter the engine uses)
 * and the credential source. Sessions and credentials from before are
 * freed. Returns WS_OK. */
int32_t ws_kos_tls_setup(const ws_net_ops* net, void* net_ctx, const ws_kos_tls_source* source);

/* The engine's TLS table. */
extern const ws_tls_ops ws_kos_tls_ops;

/* Sessions open now (0 after a clean stop), credentials held (0 or 1). */
uint32_t ws_kos_tls_sessions_open(void);
uint32_t ws_kos_tls_credentials_open(void);

/* The last failure, its text, and Mbed TLS's code for it (0 when none). */
int32_t ws_kos_tls_reason(void);
const char* ws_kos_tls_reason_text(int32_t reason);
int32_t ws_kos_tls_library_error(void);

/* The negotiated suite of a session, for tests and the log ("" if none). */
const char* ws_kos_tls_suite(ws_handle session);

#endif
