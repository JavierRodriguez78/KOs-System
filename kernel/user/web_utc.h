#ifndef KOS_WEB_UTC_H
#define KOS_WEB_UTC_H

#include <kos/user_system.h>

/* The TLS adapter must validate over the entire interval, or fail closed.
 * These are Unix seconds, never use them for waiting or timeouts. */
typedef struct { uint64_t earliest, latest; } kos_web_utc_window;
uint32_t kos_web_utc_for_certificates(kos_web_utc_window* out);
const char* kos_web_utc_error(uint32_t status);

#endif
