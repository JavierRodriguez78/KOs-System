/* KOs file adapter (ws_kos_fs.h). */
#include "ws_kos_fs.h"

void ws_kos_fs_init(ws_kos_fs* fs, const ws_kos_fs_sys* sys) {
    if (!fs) return;
    fs->sys = sys;
    fs->path[0] = 0;
}

int32_t ws_kos_fs_error(int32_t status) {
    if (status >= 0) return status;
    switch (status) {
    case KOS_SC_E_NOT_FOUND: case KOS_SC_E_IS_DIR: return WS_E_NOT_FOUND;
    case KOS_SC_E_ACCESS: case KOS_SC_E_ARGUMENT: return WS_E_FORBIDDEN;
    case KOS_SC_E_TOO_LONG: return WS_E_TOO_LONG;
    case KOS_SC_E_CAPACITY: return WS_E_FULL;
    case KOS_SC_E_AGAIN: return WS_E_AGAIN;
    case KOS_SC_E_HANDLE: case KOS_SC_E_ADDRESS: return WS_E_INVALID;
    case KOS_SC_E_OPERATION: case KOS_SC_E_UNSUPPORTED: case KOS_SC_E_VERSION: return WS_E_ADAPTER;
    default: return WS_E_IO;      /* E_IO: the file changed or the disk failed */
    }
}

static ws_kos_fs* ws_fs_of(void* ctx) {
    ws_kos_fs* fs = ctx ? &((ws_kos_platform*)ctx)->fs : 0;
    return fs && fs->sys ? fs : 0;
}

/* a NUL-terminated copy of a name the engine gives with a length */
static int32_t ws_fs_name(ws_kos_fs* fs, const char* name, uint32_t length) {
    if (!name || length == 0) return WS_E_INVALID;
    if (length >= sizeof fs->path) return WS_E_TOO_LONG;
    for (uint32_t i = 0; i < length; ++i) {
        if (!name[i]) return WS_E_INVALID;
        fs->path[i] = name[i];
    }
    fs->path[length] = 0;
    return WS_OK;
}

static int32_t ws_fs_open_as(void* ctx, const char* name, uint32_t length, uint32_t mode,
                             uint32_t root, ws_handle* out) {
    ws_kos_fs* fs = ws_fs_of(ctx);
    if (!fs || !out) return WS_E_INVALID;
    *out = WS_NO_HANDLE;
    const int32_t r = ws_fs_name(fs, name, length);
    if (r) return r;
    const int32_t h = fs->sys->open(fs->path, mode, root);
    if (h < 0) return ws_kos_fs_error(h);
    if (h == 0) return WS_E_ADAPTER;
    *out = h;
    return WS_OK;
}

static int32_t ws_fs_open_root(void* ctx, const char* path, uint32_t length, ws_handle* out) {
    return ws_fs_open_as(ctx, path, length, KOS_SC_OPEN_WEB_ROOT, 0, out);
}

static int32_t ws_fs_open(void* ctx, ws_handle root, const char* rel, uint32_t length, ws_handle* out) {
    if (root <= 0) return WS_E_INVALID;
    return ws_fs_open_as(ctx, rel, length, KOS_SC_OPEN_WEB_FILE, (uint32_t)root, out);
}

static int32_t ws_fs_size(void* ctx, ws_handle file, uint64_t* out) {
    ws_kos_fs* fs = ws_fs_of(ctx);
    if (!fs || !out || file <= 0) return WS_E_INVALID;
    uint8_t none;
    uint32_t size = 0;
    const int32_t r = fs->sys->read_at((uint32_t)file, 0, &none, 0, &size);
    if (r < 0) return ws_kos_fs_error(r);
    *out = size;
    return WS_OK;
}

static int32_t ws_fs_read(void* ctx, ws_handle file, uint64_t offset, void* buf, uint32_t cap, uint32_t* got) {
    ws_kos_fs* fs = ws_fs_of(ctx);
    if (got) *got = 0;
    if (!fs || !got || !buf || file <= 0) return WS_E_INVALID;
    if (offset > 0xFFFFFFFFull) return WS_E_INVALID;    /* FAT32 files end below 4 GiB */
    const uint32_t len = cap < KOS_SC_READ_AT_BYTES ? cap : KOS_SC_READ_AT_BYTES;
    uint32_t size = 0;
    const int32_t r = fs->sys->read_at((uint32_t)file, (uint32_t)offset, buf, len, &size);
    if (r < 0) return ws_kos_fs_error(r);
    if ((uint32_t)r > len) return WS_E_ADAPTER;
    *got = (uint32_t)r;
    return WS_OK;
}

static int32_t ws_fs_close(void* ctx, ws_handle h) {
    ws_kos_fs* fs = ws_fs_of(ctx);
    if (!fs || h <= 0) return WS_E_INVALID;
    return ws_kos_fs_error(fs->sys->close((uint32_t)h));
}

const ws_fs_ops ws_kos_fs_ops = { ws_fs_open_root, ws_fs_open, ws_fs_size, ws_fs_read, ws_fs_close };
