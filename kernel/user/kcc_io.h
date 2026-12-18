#pragma once
#include <kos/user_syscall.h>

static int kcc_argc;
static char** kcc_argv;
static kos_user_process_info_t kcc_process;

static int32_t kcc_call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    for (unsigned i = 0; i < 8192; ++i) {
        const int32_t r = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
        if (r != KOS_SC_E_AGAIN) return r;
        kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
    }
    return KOS_SC_E_AGAIN;
}

static int32_t kcc_read_source(const int8_t* path, uint8_t* dst, uint32_t cap) {
    const int32_t fd = kcc_call(KOS_SC_FILE_OPEN, (uint32_t)path, KOS_SC_OPEN_READ, 0);
    if (fd < 0) return fd;
    uint32_t used = 0;
    int32_t r = 0;
    while (used < cap) {
        const uint32_t n = cap - used < KOS_SC_IO_BYTES ? cap - used : KOS_SC_IO_BYTES;
        r = kcc_call(KOS_SC_FILE_READ, fd, (uint32_t)(dst + used), n);
        if (r <= 0) break;
        used += (uint32_t)r;
    }
    if (used == cap) {
        uint8_t extra;
        r = kcc_call(KOS_SC_FILE_READ, fd, (uint32_t)&extra, 1);
        if (r > 0) r = KOS_SC_E_TOO_LONG;
    }
    kcc_call(KOS_SC_FILE_CLOSE, fd, 0, 0);
    return r < 0 ? r : (int32_t)used;
}

static void kcc_diagnostic_output(const int8_t* line) {
    while (*line) {
        uint32_t n = 0;
        while (n < KOS_SC_MAX_WRITE && line[n]) ++n;
        if (kcc_call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)line, n) < 0) return;
        line += n;
    }
}

#define kos_puts kcc_diagnostic_output
#define kos_readfile kcc_read_source
#define kos_argc() (kcc_argc)
#define kos_argv(i) (kcc_argv[i])
#define kos_cwd() (kcc_process.cwd)
#define kos_writefile(path, bytes, size, mode) kcc_call(KOS_SC_BUILD_PUBLISH, (uint32_t)(bytes), (size), 0)
