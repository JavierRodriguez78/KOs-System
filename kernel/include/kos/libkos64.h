#ifndef KOS_LIBKOS64_H
#define KOS_LIBKOS64_H

/* The minimal x86-64 Ring 3 SDK (#386, tracker #378).
 *
 * A program is a static ELF64 executable:
 *
 *   #include <kos/libkos64.h>
 *   int main(unsigned long arg) { kos_puts("hi\n"); return 0; }
 *
 * built with -m64 -ffreestanding -nostdlib -fno-pic -fno-pie -mno-red-zone
 * -mgeneral-regs-only, linked with -static -T sdk/elf64.ld against
 * sdk/crt0.S and sdk/libkos64.c (see kernel/cmake/x86_64/CMakeLists.txt and
 * kernel/docs/x86_64-elf.md).
 *
 * crt0 (_start): the stack aligned to 16 bytes, RBP 0, main(arg), where arg
 * is SPAWN's argument; main's return value is the exit code (0-255, others
 * are cut to the low byte). Nothing else is set up: no argv, no environment,
 * no heap, no TLS. */
#include <kos/user_syscall64.h>
#include <kos/user_image64.h>

typedef __SIZE_TYPE__ kos_size_t;
typedef __INT64_TYPE__ kos_i64;
typedef __UINT64_TYPE__ kos_u64;

/* System calls (negative results are KOS64_SC_E_*) */
kos_i64 kos_write(const void* text, kos_size_t bytes);    /* to the console, any length */
kos_i64 kos_puts(const char* text);
__attribute__((noreturn)) void kos_exit(int code);
kos_i64 kos_yield(void);
kos_i64 kos_sleep_ticks(kos_u64 ticks);                   /* 1-100 ticks of 10 ms */
kos_i64 kos_uptime_ms(void);
kos_i64 kos_spawn(kos_u64 program, kos_u64 arg);          /* the child's pid */
kos_i64 kos_wait(kos_u64 pid, kos64_wait_t* record);      /* pid 0: any child */

/* Text: a decimal or hexadecimal number into buf (no terminator added);
 * the number of characters */
kos_size_t kos_format_dec(char* buf, kos_u64 value);
kos_size_t kos_format_hex(char* buf, kos_u64 value);      /* 0x... */
kos_i64 kos_put_dec(kos_u64 value);
kos_i64 kos_put_hex(kos_u64 value);

/* What the compiler may call, and the usual helpers */
void* memset(void* dst, int c, kos_size_t n);
void* memcpy(void* dst, const void* src, kos_size_t n);
void* memmove(void* dst, const void* src, kos_size_t n);
int memcmp(const void* a, const void* b, kos_size_t n);
kos_size_t strlen(const char* s);

int main(unsigned long arg);

#endif
