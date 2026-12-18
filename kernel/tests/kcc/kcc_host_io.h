/* kcc on Linux for the host tests: the Ring 3 compiler (KOS_KCC_USER_COMPILER)
 * with its file reads, diagnostics and published output on host files.
 * Built 32-bit (-m32), as the generated code is i386. */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define LIBC__STDINT_H              /* glibc's types instead of KOs's */
#include <kos/user_syscall.h>

static int kcc_argc;
static char** kcc_argv;
static kos_user_process_info_t kcc_process;
static const char* kcc_host_output;  /* where BUILD_PUBLISH writes */

static int32_t kcc_call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    (void)b; (void)c;
    if (op == KOS_SC_PROCESS_INFO) {
        kos_user_process_info_t* p = (kos_user_process_info_t*)(uintptr_t)a;
        memset(p, 0, sizeof(*p));
        if (!getcwd(p->cwd, sizeof(p->cwd))) strcpy(p->cwd, "/");
        return 0;
    }
    return -38;
}

static void kos_puts(const int8_t* s) { fputs((const char*)s, stdout); fflush(stdout); }

static int32_t kos_readfile(const int8_t* path, uint8_t* dst, uint32_t cap) {
    FILE* f = fopen((const char*)path, "rb");
    if (!f) return -2;
    size_t n = fread(dst, 1, cap, f);
    int extra = fgetc(f);
    fclose(f);
    return extra != EOF ? -36 : (int32_t)n;
}

static int32_t kos_writefile(const int8_t* path, const uint8_t* bytes, uint32_t size, int mode) {
    (void)mode;
    const char* to = kcc_host_output ? kcc_host_output : (const char*)path;
    FILE* f = fopen(to, "wb");
    if (!f) return -5;
    size_t n = fwrite(bytes, 1, size, f);
    fclose(f);
    return (int32_t)n;
}

#define kos_argc() (kcc_argc)
#define kos_argv(i) (kcc_argv[i])
#define kos_cwd() (kcc_process.cwd)
