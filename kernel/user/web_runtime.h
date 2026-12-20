#ifndef KOS_WEB_RUNTIME_H
#define KOS_WEB_RUNTIME_H

#include <kos/user_syscall.h>

/* Document-lifetime arena. The caller owns its storage and resets it only
   after discarding all allocations. No individual free or hidden growth. */
typedef struct {
    uint8_t* base;
    uint32_t capacity;
    uint32_t used;
} kos_web_arena;

void* kos_web_alloc(kos_web_arena* arena, uint32_t bytes);
void kos_web_reset(kos_web_arena* arena);

/* Return bytes consumed, 0 at end, or KOS_SC_E_ARGUMENT on invalid UTF-8.
   On failure the output scalar is unchanged. */
int32_t kos_web_utf8(const uint8_t* bytes, uint32_t size, uint32_t* scalar);

int32_t kos_web_now_us(uint64_t* out);
/* Read at most KOS_SC_IO_BYTES from a file, then close; return bytes or ABI error. */
int32_t kos_web_read(const char* path, void* out, uint32_t capacity);

#endif
