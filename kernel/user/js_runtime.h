/* The C library under the bundled QuickJS (#162, kernel/docs/browser-js.md).
 *
 * js_runtime.c and js_math.c implement the libc and libm names QuickJS's core
 * uses (kernel/user/js_libc). They make no system calls: the program that
 * embeds the engine gives them a heap and, if it wants Date to tick, a clock.
 * The same objects run in KOs's renderer and in the host's Test262 runner
 * (tools/js_test262.py). */
#ifndef KOS_JS_RUNTIME_H
#define KOS_JS_RUNTIME_H

#ifndef LIBC__STDINT_H              /* the renderer has KOs's own stdint.h */
#include <stdint.h>
#endif

/* malloc/realloc/free serve from this one arena (8-byte aligned, at least
 * 64 KiB). Calling it again forgets every earlier block. */
void kos_js_heap_init(void *base, uint32_t bytes);
/* Bytes in blocks handed out now, and the most ever */
uint32_t kos_js_heap_used(void);
uint32_t kos_js_heap_peak(void);

/* Microseconds since the Unix epoch for Date, or 0 when unknown (Date then
 * starts at the epoch). Without a clock Date.now() stays 0. */
void kos_js_set_clock(uint64_t (*now_us)(void));

/* Called instead of abort() and failed asserts; must not return. Without one
 * the runtime spins forever. */
void kos_js_set_fatal(void (*fatal)(const char *why));

/* Rounds every x87 operation to double precision, as ECMAScript requires.
 * Call it once on each thread before running scripts. js_math.c raises the
 * precision inside its own functions and restores it. */
void kos_js_fpu_double(void);

#endif
