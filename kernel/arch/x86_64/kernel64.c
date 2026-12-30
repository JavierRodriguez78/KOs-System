/* The x86-64 kernel's C entry (#380).
 *
 * entry.S has switched to long mode. This checks that it really is running
 * there (EFER.LMA, paging, PAE, the 64-bit code segment) and that .bss is
 * zero, installs diagnostic traps for the CPU exceptions,
 * then prints the "long mode verified" marker and halts. Drivers, the memory
 * map (#381) and interrupts (#384) come later.
 *
 * Command line (Multiboot2 tag 1), for the boot test only:
 *   kos64.selftest=ud2   raise #UD after the marker
 *   kos64.selftest=pf    touch an unmapped address (#PF) after the marker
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

/* ---- diagnostic traps */

struct kos64_trap_frame {
    uint64_t vector, error, rip, cs, rflags, rsp, ss;
};

static const char* const kExceptionNames[32] = {
    "#DE divide error", "#DB debug", "NMI", "#BP breakpoint", "#OF overflow", "#BR bound range",
    "#UD invalid opcode", "#NM no FPU", "#DF double fault", "coprocessor overrun", "#TS invalid TSS",
    "#NP segment not present", "#SS stack fault", "#GP general protection", "#PF page fault", "reserved",
    "#MF x87 error", "#AC alignment check", "#MC machine check", "#XM SIMD error", "#VE virtualization",
    "#CP control protection", "reserved", "reserved", "reserved", "reserved", "reserved", "reserved",
    "#HV hypervisor injection", "#VC VMM communication", "#SX security", "reserved",
};

void kos64_trap(const struct kos64_trap_frame* f) {
    kos64_puts("KOS64: exception ");
    kos64_put_dec(f->vector);
    kos64_puts(" (");
    kos64_puts(f->vector < 32 ? kExceptionNames[f->vector] : "?");
    kos64_puts(") error ");
    kos64_put_hex(f->error);
    kos64_puts(" at RIP ");
    kos64_put_hex(f->rip);
    kos64_puts(" CS ");
    kos64_put_hex(f->cs);
    kos64_puts(" RSP ");
    kos64_put_hex(f->rsp);
    if (f->vector == 14) { kos64_puts(" CR2 "); kos64_put_hex(read_cr2()); }
    kos64_puts("\nKOS64: halted\n");
}

struct idt_gate {
    uint16_t offset_low, selector;
    uint8_t ist, type_attr;
    uint16_t offset_mid;
    uint32_t offset_high, zero;
} __attribute__((packed));
struct idt_pointer { uint16_t limit; uint64_t base; } __attribute__((packed));

extern const uint64_t kos64_trap_stubs[32];
static struct idt_gate g_idt[32] __attribute__((aligned(16)));

static void install_traps(void) {
    for (int v = 0; v < 32; ++v) {
        const uint64_t a = kos64_trap_stubs[v];
        g_idt[v].offset_low = (uint16_t)a;
        g_idt[v].selector = 0x08;
        g_idt[v].ist = 0;
        g_idt[v].type_attr = 0x8E;   /* present, ring 0, 64-bit interrupt gate */
        g_idt[v].offset_mid = (uint16_t)(a >> 16);
        g_idt[v].offset_high = (uint32_t)(a >> 32);
        g_idt[v].zero = 0;
    }
    const struct idt_pointer p = {sizeof g_idt - 1, (uint64_t)(uintptr_t)g_idt};
    __asm__ volatile("lidt %0" : : "m"(p));
}

/* ---- Multiboot2 information (only what this step needs; #381 reads the rest) */

struct mb2_tag { uint32_t type, size; };

static const char* boot_cmdline(uint32_t info, uint32_t* total, uint32_t* tags) {
    const uint8_t* base = (const uint8_t*)(uintptr_t)info;
    *total = *(const uint32_t*)base;
    *tags = 0;
    const char* cmdline = "";
    /* Walk at most the advertised size; every tag is 8-byte aligned. */
    for (uint32_t off = 8; off + sizeof(struct mb2_tag) <= *total;) {
        const struct mb2_tag* t = (const struct mb2_tag*)(base + off);
        if (t->type == 0 || t->size < sizeof *t || t->size > *total - off) break;
        ++*tags;
        if (t->type == 1) cmdline = (const char*)(t + 1);
        off += (t->size + 7u) & ~7u;
    }
    return cmdline;
}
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
    install_traps();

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

    uint32_t total = 0, tags = 0;
    const char* cmdline = boot_cmdline(info, &total, &tags);
    kos64_puts("KOS64: long mode verified: EFER ");
    kos64_put_hex(efer);
    kos64_puts(" CR0 ");
    kos64_put_hex(cr0);
    kos64_puts(" CR4 ");
    kos64_put_hex(cr4);
    kos64_puts(" CS ");
    kos64_put_hex(cs);
    kos64_puts("\nKOS64: Multiboot2 information at ");
    kos64_put_hex(info);
    kos64_puts(", ");
    kos64_put_dec(total);
    kos64_puts(" bytes, ");
    kos64_put_dec(tags);
    kos64_puts(" tags; command line \"");
    kos64_puts(cmdline);
    kos64_puts("\"\n");

    if (has_word(cmdline, "kos64.selftest=ud2")) {
        kos64_puts("KOS64: self-test: invalid opcode\n");
        __asm__ volatile("ud2");
    }
    if (has_word(cmdline, "kos64.selftest=pf")) {
        kos64_puts("KOS64: self-test: page fault\n");
        (void)*(volatile uint64_t*)(uintptr_t)0x40000000ull;   /* first byte past the 1 GiB map */
    }
    kos64_puts("KOS64: kernel ready (long mode); halting\n");
}
