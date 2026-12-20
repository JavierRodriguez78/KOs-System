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

int32_t kos_web_utf8(const uint8_t* bytes, uint32_t size, uint32_t* scalar) {
    if (!size) return 0;
    if (!bytes || !scalar) return KOS_SC_E_ARGUMENT;
    const uint8_t lead = bytes[0];
    uint32_t value, count, minimum;
    if (lead < 0x80) {
        *scalar = lead;
        return 1;
    } else if (lead >= 0xc2 && lead <= 0xdf) {
        value = lead & 0x1fu; count = 2; minimum = 0x80;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        value = lead & 0x0fu; count = 3; minimum = 0x800;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        value = lead & 0x07u; count = 4; minimum = 0x10000;
    } else {
        return KOS_SC_E_ARGUMENT;
    }
    if (count > size) return KOS_SC_E_ARGUMENT;
    for (uint32_t i = 1; i < count; ++i) {
        if ((bytes[i] & 0xc0u) != 0x80u) return KOS_SC_E_ARGUMENT;
        value = (value << 6) | (bytes[i] & 0x3fu);
    }
    if (value < minimum || (value >= 0xd800 && value <= 0xdfff) || value > 0x10ffff)
        return KOS_SC_E_ARGUMENT;
    *scalar = value;
    return (int32_t)count;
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
