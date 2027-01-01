/* KOs file adapter of the web server engine (#617): ws_fs_ops over the
 * kernel's read-only web content calls (KOS_SC_OPEN_WEB_ROOT and
 * KOS_SC_OPEN_WEB_FILE, kernel/docs/webserver-static.md).
 *
 * The kernel, not this adapter, decides what may be opened: a root inside
 * the caller's home or /srv, files below it by exact name, of a served type,
 * nothing hidden; and every read fails once the file changed. The adapter
 * only copies names into NUL-terminated buffers, bounds reads and maps the
 * kernel's results. Calls go through ws_kos_fs_sys so the host test
 * (kernel/tests/webserver/test_ws_kos_fs.c) drives it against a fake.
 *
 * One ctx serves every adapter of a ws_platform: ws_kos_platform keeps the
 * socket adapter first (its ops take ctx as a ws_kos_net) and the file
 * adapter after it. */
#ifndef KOS_WS_KOS_FS_H
#define KOS_WS_KOS_FS_H

#include "ws_kos_net.h"

typedef struct ws_kos_fs_sys {
    /* FILE_OPEN: mode KOS_SC_OPEN_WEB_ROOT (root 0) or KOS_SC_OPEN_WEB_FILE */
    int32_t (*open)(const char* path, uint32_t mode, uint32_t root);
    /* FILE_READ_AT: at most KOS_SC_READ_AT_BYTES; sets *file_size */
    int32_t (*read_at)(uint32_t handle, uint32_t offset, void* buf, uint32_t len, uint32_t* file_size);
    int32_t (*close)(uint32_t handle);
} ws_kos_fs_sys;

typedef struct ws_kos_fs {
    const ws_kos_fs_sys* sys;
    char path[KOS_SC_PATH_CAPACITY];
} ws_kos_fs;

typedef struct ws_kos_platform {
    ws_kos_net net;             /* first: ws_kos_net_ops take ctx as this */
    ws_kos_fs fs;
} ws_kos_platform;

void ws_kos_fs_init(ws_kos_fs* fs, const ws_kos_fs_sys* sys);
/* The engine's file table; its ctx is a ws_kos_platform. */
extern const ws_fs_ops ws_kos_fs_ops;
/* KOS_SC_E_* of the file calls to WS_E_*. */
int32_t ws_kos_fs_error(int32_t status);

#endif
