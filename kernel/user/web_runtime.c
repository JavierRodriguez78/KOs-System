#include "web_runtime.h"

void* kos_web_alloc(kos_web_arena* arena, uint32_t bytes) {
    if (!arena || !arena->base || !bytes || arena->used > arena->capacity)
        return 0;
    const uint32_t available = arena->capacity - arena->used;
    const uintptr_t address = (uintptr_t)(arena->base + arena->used);
    const uint32_t alignment = (uint32_t)(-address & 15u);
    if (alignment > available || bytes > available - alignment) return 0;
    const uint32_t offset = arena->used + alignment;
    arena->used = offset + bytes;
    return arena->base + offset;
}

void kos_web_reset(kos_web_arena* arena) {
    if (arena) arena->used = 0;
}

static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}

static int32_t file_call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        int32_t result = call(op, a, b, c);
        if (result != KOS_SC_E_AGAIN) return result;
        call(KOS_SC_YIELD, 0, 0, 0);
    }
    return KOS_SC_E_AGAIN;
}

int32_t kos_web_now_us(uint64_t* out) {
    if (!out) return KOS_SC_E_ARGUMENT;
    const int32_t r = call(KOS_SC_UPTIME, (uint32_t)(uintptr_t)out, sizeof(*out), 0);
    return r < 0 ? r : KOS_SC_OK;
}

int32_t kos_web_read(const char* path, void* out, uint32_t capacity) {
    if (!path || !out || !capacity || capacity > KOS_SC_IO_BYTES)
        return KOS_SC_E_ARGUMENT;
    const int32_t fd = file_call(KOS_SC_FILE_OPEN, (uint32_t)(uintptr_t)path, KOS_SC_OPEN_READ, 0);
    if (fd < 0) return fd;
    const int32_t n = file_call(KOS_SC_FILE_READ, (uint32_t)fd, (uint32_t)(uintptr_t)out, capacity);
    const int32_t rc = call(KOS_SC_FILE_CLOSE, (uint32_t)fd, 0, 0);
    return n < 0 ? n : (rc < 0 ? rc : n);
}
