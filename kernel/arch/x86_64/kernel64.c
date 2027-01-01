/* The x86-64 kernel's C entry (#380).
 *
 * entry.S has switched to long mode. This checks that it really is running
 * there (EFER.LMA, paging, PAE, the 64-bit code segment) and that .bss is
 * zero, installs diagnostic traps for the CPU exceptions,
 * prints the "long mode verified" marker, reads the boot information
 * through the contract of #381, builds the kernel's own address space and
 * checks its protections (vm64.cpp, #383), starts interrupts and the clock
 * (interrupts64.cpp, #384), starts the other processors (smp64.cpp, #387),
 * runs the Ring 3 processes on all of them (process64.cpp, #385), starts the
 * base drivers and the desktop (drivers64.cpp, #388) and idles in hlt.
 *
 * Command line (Multiboot2 tag 1), for the boot test only:
 *   kos64.selftest=ud2   raise #UD after the marker
 *   kos64.selftest=pf    touch an unmapped low address (#PF) after the marker
 *   kos64.selftest=kfault-in-program   a kernel fault in the timer handler
 *                        while a Ring 3 program runs: still a kernel panic
 *   kos64.selftest=kfault-on-ap   the same in the last AP's timer handler
 *                        while processes run on every CPU (#387): a panic
 *                        on that CPU, the others stopped by an NMI
 */
#include <stdint.h>
#include <lib/libc/string.h>
#include "serial64.h"

#define COM1 0x3F8
#define MB2_BOOT_MAGIC 0x36d76289u

/* ---- serial output */

void kos64_putc(char c) {
    if (c == '\n') kos64_putc('\r');
    for (unsigned spin = 0; spin < 100000 && !(kos64_inb(COM1 + 5) & 0x20); ++spin) {}
    kos64_outb(COM1, (uint8_t)c);
}
void kos64_puts(const char* s) { while (*s) kos64_putc(*s++); }
void kos64_put_hex(uint64_t v) {
    kos64_puts("0x");
    int started = 0;
    for (int shift = 60; shift >= 0; shift -= 4) {
        const unsigned d = (unsigned)(v >> shift) & 0xF;
        if (!d && !started && shift) continue;
        started = 1;
        kos64_putc((char)(d < 10 ? '0' + d : 'a' + d - 10));
    }
}
void kos64_put_dec(uint64_t v) {
    char buf[21];
    int i = 20;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    kos64_puts(&buf[i]);
}

/* ---- CPU state */

static inline uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}
static inline uint64_t read_cr0(void) { uint64_t v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
static inline uint64_t read_cr2(void) { uint64_t v; __asm__ volatile("mov %%cr2, %0" : "=r"(v)); return v; }
static inline uint64_t read_cr4(void) { uint64_t v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
static inline uint16_t read_cs(void) { uint16_t v; __asm__ volatile("mov %%cs, %0" : "=r"(v)); return v; }

/* ---- interrupts: interrupts64.cpp (#384) */

void kos64_idt_install(void);
/* Timers, then a Ring 3 program with interrupts on; false on failure */
int kos64_interrupts_start(const char* cmdline);

/* ---- boot information: kernel/include/boot/boot_info.hpp (#381), in boot_info64.cpp */

const char* kos64_boot_info(uint32_t magic, uint32_t info);
/* vm64.cpp: the kernel's address space; calls back kos64_after_vm on the
 * new, guarded stack. Returns only on failure. */
void kos64_vm_start(const char* cmdline);
/* smp64.cpp (#387): the other processors from ACPI, started and checked;
 * 0 when the kernel must stop */
int kos64_smp_start(const char* cmdline);
/* process64.cpp (#385): init and every process it starts, to the last one */
int kos64_processes_run(const char* cmdline);
void kos64_drivers_start(const char* cmdline);
void kos64_session_start(const char* cmdline);
void kos64_desktop_ready(void);
void kos64_processes_session(void);
void kos64_firmware_report(void);

static int has_word(const char* s, const char* w) {
    const size_t n = strlen(w);
    for (const char* p = s; *p; ++p)
        if ((p == s || p[-1] == ' ') && !strncmp(p, w, n) && (p[n] == 0 || p[n] == ' ')) return 1;
    return 0;
}

/* .bss probe: must read as zero (the 32-bit stage clears .bss). */
static volatile uint64_t g_bss_probe[4];

static int check(const char* what, int ok) {
    if (!ok) { kos64_puts("KOS64: error: "); kos64_puts(what); kos64_puts("\n"); }
    return ok;
}

void kos_x86_64_main(uint32_t magic, uint32_t info) {
    kos64_puts("KOS64: stage 64-bit entered\n");
    kos64_idt_install();

    const uint64_t efer = rdmsr(0xC0000080), cr0 = read_cr0(), cr4 = read_cr4();
    const uint16_t cs = read_cs();
    int ok = 1;
    ok &= check("EFER.LMA is clear: not in long mode", (efer >> 10) & 1);
    ok &= check("paging is off (CR0.PG)", (cr0 >> 31) & 1);
    ok &= check("PAE is off (CR4.PAE)", (cr4 >> 5) & 1);
    ok &= check("CS is not the 64-bit code segment", cs == 0x08);
    ok &= check(".bss is not zero", !(g_bss_probe[0] | g_bss_probe[1] | g_bss_probe[2] | g_bss_probe[3]));
    ok &= check("not started by a Multiboot2 loader", magic == MB2_BOOT_MAGIC);
    if (!ok) { kos64_puts("KOS64: halted\n"); return; }

    kos64_puts("KOS64: long mode verified: EFER ");
    kos64_put_hex(efer);
    kos64_puts(" CR0 ");
    kos64_put_hex(cr0);
    kos64_puts(" CR4 ");
    kos64_put_hex(cr4);
    kos64_puts(" CS ");
    kos64_put_hex(cs);
    kos64_puts("\n");

    const char* cmdline = kos64_boot_info(magic, info);
    if (!cmdline) { kos64_puts("KOS64: halted\n"); return; }
    kos64_vm_start(cmdline);
    kos64_puts("KOS64: halted\n");
}

/* In the kernel's own address space, on its guarded stack */
void kos64_after_vm(const char* cmdline) {
    if (!kos64_interrupts_start(cmdline)) {
        kos64_puts("KOS64: halted\n");
        for (;;) __asm__ volatile("cli; hlt");
    }
    kos64_puts("KOS64: command line \"");
    kos64_puts(cmdline);
    kos64_puts("\"\n");
    kos64_firmware_report();   /* which firmware this run is evidence for (#390) */

    if (has_word(cmdline, "kos64.selftest=ud2")) {
        kos64_puts("KOS64: self-test: invalid opcode\n");
        __asm__ volatile("ud2");
    }
    if (has_word(cmdline, "kos64.selftest=pf")) {
        kos64_puts("KOS64: self-test: page fault\n");
        uint64_t v;   /* the low half is empty once the kernel's space is loaded */
        __asm__ volatile("movq (%1), %0" : "=r"(v) : "r"(0x40000000ull) : "memory");
        (void)v;
    }
    if (!kos64_smp_start(cmdline)) {
        kos64_puts("KOS64: halted\n");
        for (;;) __asm__ volatile("cli; hlt");
    }
    if (!kos64_processes_run(cmdline)) {
        kos64_puts("KOS64: halted\n");
        for (;;) __asm__ volatile("cli; hlt");
    }
    kos64_drivers_start(cmdline);
    kos64_session_start(cmdline);   /* the data partition, if any (#389) */
    kos64_puts("KOS64: kernel ready (long mode); halting\n");
    kos64_desktop_ready();
    kos64_processes_session();   /* idle: hlt between interrupts; the shell runs from the disk */
}
