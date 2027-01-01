/* Host test of the KOs file adapter (#617): kernel/user/webserver/platform/ws_kos_fs.c
 * against a fake kernel, alone and under the static module (ws_static).
 * Build: cc -std=c11 -I kernel/include -I kernel/user/webserver this file
 *        ws_kos_fs.c ws_kos_net.c and the engine sources. */
#include <stdio.h>
#include <string.h>
#include "platform/ws_kos_fs.h"
#include "ws_static.h"
#include "ws_router.h"

static int failures, checks;
#define CHECK(c) do { ++checks; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { ++checks; long long va_ = (long long)(a), vb_ = (long long)(b); \
    if (va_ != vb_) { printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, va_, vb_); ++failures; } } while (0)

/* ---- fake kernel ---- */
static struct {
    char path[KOS_SC_PATH_CAPACITY + 8];
    uint32_t mode, root, opens, closes, reads, last_len, last_offset;
    int32_t open_result, read_result, close_result;
    const char* content;
    uint32_t size;
    int change_after;           /* reads before the "file" changes (-1: never) */
} k;

static int32_t f_open(const char* path, uint32_t mode, uint32_t root) {
    ++k.opens;
    strncpy(k.path, path, sizeof k.path - 1);
    k.mode = mode;
    k.root = root;
    return k.open_result;
}

static int32_t f_read_at(uint32_t h, uint32_t offset, void* buf, uint32_t len, uint32_t* size) {
    (void)h;
    ++k.reads;
    k.last_len = len;
    k.last_offset = offset;
    if (k.read_result < 0) return k.read_result;
    if (k.change_after == 0) return KOS_SC_E_IO;     /* the kernel saw another entry or size */
    if (k.change_after > 0 && len) --k.change_after;
    *size = k.size;
    if (offset >= k.size || !len) return 0;
    const uint32_t n = k.size - offset < len ? k.size - offset : len;
    memcpy(buf, k.content + offset, n);
    return (int32_t)n;
}

static int32_t f_close(uint32_t h) { (void)h; ++k.closes; return k.close_result; }
static const ws_kos_fs_sys fake = { f_open, f_read_at, f_close };

static ws_kos_platform plat;

static void reset(void) {
    memset(&k, 0, sizeof k);
    k.open_result = 41;
    k.change_after = -1;
    ws_kos_fs_init(&plat.fs, &fake);
}

static void test_open(void) {
    reset();
    ws_handle h = 99;
    CHECK_EQ(ws_kos_fs_ops.open_root(&plat, "/home/users/0/wwwXX", 17, &h), WS_OK);
    CHECK_EQ(h, 41);
    CHECK(strcmp(k.path, "/home/users/0/www") == 0);        /* exactly the given length */
    CHECK_EQ(k.mode, KOS_SC_OPEN_WEB_ROOT);
    CHECK_EQ(k.root, 0);
    k.open_result = 42;
    CHECK_EQ(ws_kos_fs_ops.open(&plat, 41, "sub/index.html", 14, &h), WS_OK);
    CHECK_EQ(h, 42);
    CHECK_EQ(k.mode, KOS_SC_OPEN_WEB_FILE);
    CHECK_EQ(k.root, 41);
    CHECK(strcmp(k.path, "sub/index.html") == 0);
    /* names the engine could pass that never reach the kernel */
    const uint32_t opens = k.opens;
    CHECK_EQ(ws_kos_fs_ops.open(&plat, 41, "a\0b.html", 8, &h), WS_E_INVALID);
    CHECK_EQ(h, WS_NO_HANDLE);
    CHECK_EQ(ws_kos_fs_ops.open(&plat, 41, "x.html", 0, &h), WS_E_INVALID);
    static char longname[KOS_SC_PATH_CAPACITY + 1];
    memset(longname, 'a', sizeof longname);
    CHECK_EQ(ws_kos_fs_ops.open(&plat, 41, longname, KOS_SC_PATH_CAPACITY, &h), WS_E_TOO_LONG);
    CHECK_EQ(ws_kos_fs_ops.open(&plat, -1, "x.html", 6, &h), WS_E_INVALID);
    CHECK_EQ(ws_kos_fs_ops.open(&plat, 41, "x.html", 6, NULL), WS_E_INVALID);
    CHECK_EQ(k.opens, opens);
    /* the kernel's answers */
    const struct { int32_t kernel, engine; } map[] = {
        { KOS_SC_E_NOT_FOUND, WS_E_NOT_FOUND }, { KOS_SC_E_IS_DIR, WS_E_NOT_FOUND },
        { KOS_SC_E_ACCESS, WS_E_FORBIDDEN }, { KOS_SC_E_ARGUMENT, WS_E_FORBIDDEN },
        { KOS_SC_E_TOO_LONG, WS_E_TOO_LONG }, { KOS_SC_E_CAPACITY, WS_E_FULL },
        { KOS_SC_E_AGAIN, WS_E_AGAIN }, { KOS_SC_E_HANDLE, WS_E_INVALID },
        { KOS_SC_E_OPERATION, WS_E_ADAPTER }, { KOS_SC_E_IO, WS_E_IO },
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; ++i) {
        k.open_result = map[i].kernel;
        CHECK_EQ(ws_kos_fs_ops.open(&plat, 41, "x.html", 6, &h), map[i].engine);
        CHECK_EQ(h, WS_NO_HANDLE);
    }
    k.open_result = 0;      /* no handle is not a handle */
    CHECK_EQ(ws_kos_fs_ops.open_root(&plat, "/srv/a", 6, &h), WS_E_ADAPTER);
    /* no kernel table: nothing happens */
    ws_kos_platform empty;
    memset(&empty, 0, sizeof empty);
    CHECK_EQ(ws_kos_fs_ops.open_root(&empty, "/srv/a", 6, &h), WS_E_INVALID);
    CHECK_EQ(ws_kos_fs_ops.open_root(NULL, "/srv/a", 6, &h), WS_E_INVALID);
}

static void test_read(void) {
    reset();
    static char content[10000];
    for (size_t i = 0; i < sizeof content; ++i) content[i] = (char)('a' + i % 26);
    k.content = content;
    k.size = sizeof content;
    uint64_t size = 0;
    CHECK_EQ(ws_kos_fs_ops.size(&plat, 42, &size), WS_OK);
    CHECK_EQ(size, sizeof content);
    CHECK_EQ(k.last_len, 0);
    static char buf[20000];
    uint32_t got = 0;
    CHECK_EQ(ws_kos_fs_ops.read(&plat, 42, 0, buf, sizeof buf, &got), WS_OK);
    CHECK_EQ(k.last_len, KOS_SC_READ_AT_BYTES);      /* bounded by the kernel's read */
    CHECK_EQ(got, KOS_SC_READ_AT_BYTES);
    CHECK(memcmp(buf, content, got) == 0);
    CHECK_EQ(ws_kos_fs_ops.read(&plat, 42, 9990, buf, 100, &got), WS_OK);
    CHECK_EQ(got, 10);
    CHECK_EQ(k.last_offset, 9990);
    CHECK_EQ(ws_kos_fs_ops.read(&plat, 42, 0x100000000ull, buf, 10, &got), WS_E_INVALID);
    CHECK_EQ(ws_kos_fs_ops.read(&plat, 42, 0, NULL, 10, &got), WS_E_INVALID);
    k.read_result = KOS_SC_E_IO;
    CHECK_EQ(ws_kos_fs_ops.read(&plat, 42, 0, buf, 10, &got), WS_E_IO);
    CHECK_EQ(got, 0);
    CHECK_EQ(ws_kos_fs_ops.size(&plat, 42, &size), WS_E_IO);
    k.read_result = 0;
    CHECK_EQ(ws_kos_fs_ops.close(&plat, 42), WS_OK);
    CHECK_EQ(k.closes, 1);
    k.close_result = KOS_SC_E_HANDLE;
    CHECK_EQ(ws_kos_fs_ops.close(&plat, 42), WS_E_INVALID);
    CHECK_EQ(ws_kos_fs_ops.close(&plat, 0), WS_E_INVALID);
}

/* The static module on this adapter: a file that changes while it is sent
 * ends the response with an error, never with other bytes. */
static void test_static(void) {
    reset();
    static const char html[] = "<!doctype html><p>static</p>\n";
    k.content = html;
    k.size = sizeof html - 1;
    ws_static_state state;
    memset(&state, 0, sizeof state);
    ws_handler h;
    ws_static_handler(&h, &state);
    ws_handler_env env = { &plat, &ws_kos_fs_ops, 41, 1024 };
    ws_route_match m;
    memset(&m, 0, sizeof m);
    strcpy(m.target, "/sub/index.html");
    m.target_length = 15;
    strcpy(m.ext, ".html");
    ws_request req;
    CHECK_EQ(ws_request_init(&req, WS_METHOD_GET, 0, "/sub/", 5, NULL, 0), WS_OK);
    ws_handle job;
    ws_response_head head;
    k.open_result = 43;
    CHECK_EQ(h.ops->open(h.ctx, &env, &m, &req, &job, &head), WS_OK);
    CHECK(strcmp(k.path, "sub/index.html") == 0);            /* relative to the root */
    CHECK_EQ(k.root, 41);
    CHECK_EQ(head.content_type, WS_CT_HTML);
    CHECK_EQ(head.content_length, k.size);
    char buf[64];
    uint32_t got = 0;
    CHECK_EQ(h.ops->read(h.ctx, &env, job, buf, 10, &got), WS_OK);
    CHECK_EQ(got, 10);
    CHECK(memcmp(buf, html, 10) == 0);
    k.change_after = 0;                                       /* now it changes */
    CHECK_EQ(h.ops->read(h.ctx, &env, job, buf, sizeof buf, &got), WS_E_IO);
    CHECK_EQ(got, 0);
    h.ops->close(h.ctx, &env, job);
    CHECK_EQ(k.closes, 1);
    /* a file over the limit is refused before any byte */
    k.size = 2000;
    k.change_after = -1;
    CHECK_EQ(h.ops->open(h.ctx, &env, &m, &req, &job, &head), WS_E_LIMIT);
    CHECK_EQ(k.closes, 2);
    /* what the kernel refuses stays refused */
    k.open_result = KOS_SC_E_ACCESS;
    CHECK_EQ(h.ops->open(h.ctx, &env, &m, &req, &job, &head), WS_E_FORBIDDEN);
    k.open_result = KOS_SC_E_NOT_FOUND;
    CHECK_EQ(h.ops->open(h.ctx, &env, &m, &req, &job, &head), WS_E_NOT_FOUND);
}

int main(void) {
    test_open();
    test_read();
    test_static();
    printf("ws_kos_fs: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
