/* The built-in x86-64 Ring 3 self-test image (#385, #386): several programs
 * in one static ELF64 executable (kos/user_image64.h), each started with
 * RDI = program and RSI = argument. Only system calls (kos/user_syscall64.h)
 * reach the kernel. Linked by sdk/elf64.ld with its own entry point
 * (kos64_user_start: the FPU state is saved before anything else runs), not
 * the SDK's crt0.
 *
 * Built with -mgeneral-regs-only: the compiler never uses SSE/x87 here, so
 * the FPU test's asm blocks own those registers entirely.
 *
 * init (pid 1) drives the test and prints one "init: ...: PASS" line per
 * check. Its output must be the same on every boot: only results that do
 * not depend on timing are printed. */
#include <kos/user_syscall64.h>
#include <kos/user_image64.h>

typedef __UINT8_TYPE__ u8;
typedef __UINT16_TYPE__ u16;
typedef __UINT32_TYPE__ u32;
typedef __UINT64_TYPE__ u64;
typedef __INT64_TYPE__ i64;

void kos64_user_start(void);

/* The FPU/SSE state found at entry, saved before any other instruction */
u32 kos64_fresh_mxcsr;
u16 kos64_fresh_fsw, kos64_fresh_ftw;
u64 kos64_fresh_xmm[4] __attribute__((aligned(16)));    /* XMM0, XMM15 */
u8 kos64_fresh_env[28];

i64 kos64_main(u64 program, u64 arg);

__asm__(
    ".section .text.start, \"ax\"\n"
    ".global kos64_user_start\n"
    "kos64_user_start:\n"
    "    stmxcsr kos64_fresh_mxcsr(%rip)\n"
    "    movdqa %xmm0, kos64_fresh_xmm(%rip)\n"
    "    movdqa %xmm15, kos64_fresh_xmm+16(%rip)\n"
    "    fnstenv kos64_fresh_env(%rip)\n"
    "    xorl %ebp, %ebp\n"
    "    andq $-16, %rsp\n"
    "    call kos64_main\n"
    "    movq %rax, %rdi\n"
    "    movl $0x10004, %eax\n"          /* EXIT */
    "    xorl %esi, %esi\n"
    "    xorl %edx, %edx\n"
    "    int $0x83\n"
    "    ud2\n");

/* The compiler may emit calls to these */
void* memset(void* d, int c, unsigned long n) {
    u8* p = (u8*)d;
    while (n--) *p++ = (u8)c;
    return d;
}
void* memcpy(void* d, const void* s, unsigned long n) {
    u8* p = (u8*)d;
    const u8* q = (const u8*)s;
    while (n--) *p++ = *q++;
    return d;
}

static i64 sc(u64 op, u64 a, u64 b, u64 c) { return kos64_syscall3(KOS64_SC_ENCODE(1u, op), a, b, c); }
static void yield(void) { sc(KOS64_SC_YIELD, 0, 0, 0); }
static i64 spawn(u64 program, u64 arg) { return sc(KOS64_SC_SPAWN, program, arg, 0); }
static i64 wait_for(u64 pid, kos64_wait_t* w) { return sc(KOS64_SC_WAIT, pid, (u64)w, sizeof *w); }

/* ---- text */

typedef struct { char b[128]; u32 n; } line_t;

static void put(line_t* l, const char* s) {
    while (*s && l->n < sizeof l->b) l->b[l->n++] = *s++;
}
static void put_dec(line_t* l, u64 v) {
    char t[24];
    int i = 0;
    do { t[i++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (i && l->n < sizeof l->b) l->b[l->n++] = t[--i];
}
static void put_hex(line_t* l, u64 v) {
    put(l, "0x");
    int shift = 60;
    while (shift > 0 && !((v >> shift) & 0xF)) shift -= 4;
    for (; shift >= 0 && l->n < sizeof l->b; shift -= 4) l->b[l->n++] = "0123456789abcdef"[(v >> shift) & 0xF];
}
static void flush(line_t* l) {
    sc(KOS64_SC_CONSOLE_WRITE, KOS64_SC_STDOUT, (u64)l->b, l->n);
    l->n = 0;
}

static u32 g_failed, g_passed;

static void check(const char* what, int ok) {
    line_t l = {{0}, 0};
    put(&l, "init: ");
    put(&l, what);
    put(&l, ok ? ": PASS\n" : ": FAIL\n");
    flush(&l);
    if (ok) ++g_passed;
    else ++g_failed;
}

/* ---- ABI */

u64 kos64_regs[16];

/* Sets every register it can to a pattern, makes a system call (YIELD) with
 * DF set, then stores them all: the kernel must give each back. */
static int registers_kept(void) {
    __asm__ volatile(
        "pushq %%rbp\n"
        "movabsq $0x1111111111111111, %%rbx\n"
        "movabsq $0x2222222222222222, %%rcx\n"
        "movabsq $0x3333333333333333, %%rbp\n"
        "movabsq $0x8888888888888888, %%r8\n"
        "movabsq $0x9999999999999999, %%r9\n"
        "movabsq $0xaaaaaaaaaaaaaaaa, %%r10\n"
        "movabsq $0xbbbbbbbbbbbbbbbb, %%r11\n"
        "movabsq $0xcccccccccccccccc, %%r12\n"
        "movabsq $0xdddddddddddddddd, %%r13\n"
        "movabsq $0xeeeeeeeeeeeeeeee, %%r14\n"
        "movabsq $0xffffffffffffffff, %%r15\n"
        "movl $0x10002, %%eax\n"
        "xorl %%edi, %%edi\n"
        "xorl %%esi, %%esi\n"
        "xorl %%edx, %%edx\n"
        "std\n"
        "int $0x83\n"
        "pushfq\n"
        "cld\n"
        "popq kos64_regs+96(%%rip)\n"
        "movq %%rax, kos64_regs+0(%%rip)\n"
        "movq %%rbx, kos64_regs+8(%%rip)\n"
        "movq %%rcx, kos64_regs+16(%%rip)\n"
        "movq %%rbp, kos64_regs+24(%%rip)\n"
        "movq %%r8, kos64_regs+32(%%rip)\n"
        "movq %%r9, kos64_regs+40(%%rip)\n"
        "movq %%r10, kos64_regs+48(%%rip)\n"
        "movq %%r11, kos64_regs+56(%%rip)\n"
        "movq %%r12, kos64_regs+64(%%rip)\n"
        "movq %%r13, kos64_regs+72(%%rip)\n"
        "movq %%r14, kos64_regs+80(%%rip)\n"
        "movq %%r15, kos64_regs+88(%%rip)\n"
        "movq %%rdi, kos64_regs+104(%%rip)\n"
        "movq %%rsi, kos64_regs+112(%%rip)\n"
        "movq %%rdx, kos64_regs+120(%%rip)\n"
        "popq %%rbp\n"
        : : : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
              "memory", "cc");
    static const u64 want[12] = {0, 0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull,
                                 0x8888888888888888ull, 0x9999999999999999ull, 0xaaaaaaaaaaaaaaaaull,
                                 0xbbbbbbbbbbbbbbbbull, 0xccccccccccccccccull, 0xddddddddddddddddull,
                                 0xeeeeeeeeeeeeeeeeull, 0xffffffffffffffffull};
    for (int i = 0; i < 12; ++i)
        if (kos64_regs[i] != want[i]) return 0;
    return (kos64_regs[12] & (1u << 10)) && (kos64_regs[12] & (1u << 9)) && !(kos64_regs[12] & (3u << 12)) &&
           !kos64_regs[13] && !kos64_regs[14] && !kos64_regs[15];
}

static void abi_checks(void) {
    check("DISCOVER answers ABI version 1", kos64_syscall3(0, 0, 0, 0) == 1);
    kos64_abi_info_t info = {0, 0, 0, 0};
    check("ABI info: 16 bytes, version 1, copies up to 4096 bytes, 64-bit pointers",
          sc(KOS64_SC_GET_ABI_INFO, (u64)&info, sizeof info, 0) == 0 && info.size == 16 && info.version == 1 &&
          info.max_copy == 4096 && info.pointer_bits == 64);
    check("registers, DF and IF kept across a system call", registers_kept());
    check("selector with bits 63:32 set: E_ARGUMENT",
          kos64_syscall3((1ull << 32) | KOS64_SC_ENCODE(1u, KOS64_SC_YIELD), 0, 0, 0) == KOS64_SC_E_ARGUMENT);
    check("unknown ABI version: E_VERSION", kos64_syscall3(KOS64_SC_ENCODE(2u, KOS64_SC_YIELD), 0, 0, 0) == KOS64_SC_E_VERSION);
    check("unknown operation: E_OPERATION", sc(999, 0, 0, 0) == KOS64_SC_E_OPERATION);
    check("yield with an argument: E_ARGUMENT", sc(KOS64_SC_YIELD, 1, 0, 0) == KOS64_SC_E_ARGUMENT);
    check("CPU_INFO: a CPU among those online; with an argument: E_ARGUMENT",
          sc(KOS64_SC_CPU_INFO, 0, 0, 0) >> 16 >= 1 &&
              (sc(KOS64_SC_CPU_INFO, 0, 0, 0) & 0xFFFF) < (sc(KOS64_SC_CPU_INFO, 0, 0, 0) >> 16) &&
              sc(KOS64_SC_CPU_INFO, 1, 0, 0) == KOS64_SC_E_ARGUMENT);
    static const char text[] = "0123456789";
    check("console write of a kernel address: E_ADDRESS",
          sc(KOS64_SC_CONSOLE_WRITE, 1, 0xFFFFFFFF80000000ull, 8) == KOS64_SC_E_ADDRESS);
    check("console write of a non-canonical address: E_ADDRESS",
          sc(KOS64_SC_CONSOLE_WRITE, 1, 0x0000800000000000ull, 8) == KOS64_SC_E_ADDRESS);
    check("console write of an unmapped page: E_ADDRESS", sc(KOS64_SC_CONSOLE_WRITE, 1, 0x10000000, 8) == KOS64_SC_E_ADDRESS);
    check("console write of page 0: E_ADDRESS", sc(KOS64_SC_CONSOLE_WRITE, 1, 0, 8) == KOS64_SC_E_ADDRESS);
    check("console write of 129 bytes: E_ARGUMENT", sc(KOS64_SC_CONSOLE_WRITE, 1, (u64)text, 129) == KOS64_SC_E_ARGUMENT);
    check("console write to handle 2: E_HANDLE", sc(KOS64_SC_CONSOLE_WRITE, 2, (u64)text, 8) == KOS64_SC_E_HANDLE);
    check("ABI info into its own code (read-only): E_ADDRESS",
          sc(KOS64_SC_GET_ABI_INFO, KOS64_IMAGE_BASE, sizeof info, 0) == KOS64_SC_E_ADDRESS);
    const u64 guard = KOS64_STACK_TOP - (KOS64_STACK_PAGES + 1) * 4096ull;
    check("ABI info across the stack guard: E_ADDRESS",
          sc(KOS64_SC_GET_ABI_INFO, guard + 4096 - 8, sizeof info, 0) == KOS64_SC_E_ADDRESS);
    check("exit with 256: E_ARGUMENT, still running", sc(KOS64_SC_EXIT, 256, 0, 0) == KOS64_SC_E_ARGUMENT);
    check("sleep 0 and 101 ticks: E_ARGUMENT",
          sc(KOS64_SC_SLEEP_TICKS, 0, 0, 0) == KOS64_SC_E_ARGUMENT && sc(KOS64_SC_SLEEP_TICKS, 101, 0, 0) == KOS64_SC_E_ARGUMENT);
    check("spawn of an unknown program: E_ARGUMENT", spawn(KOS64_PROGRAMS, 0) == KOS64_SC_E_ARGUMENT);
    kos64_wait_t w;
    check("wait with no child: E_HANDLE", wait_for(0, &w) == KOS64_SC_E_HANDLE);
    check("wait for itself: E_HANDLE", wait_for(1, &w) == KOS64_SC_E_HANDLE);
    check("wait into read-only memory: E_ADDRESS",
          sc(KOS64_SC_WAIT, 0, KOS64_IMAGE_BASE, sizeof w) == KOS64_SC_E_ADDRESS);
    const i64 t0 = sc(KOS64_SC_UPTIME, 0, 0, 0);
    const i64 slept = sc(KOS64_SC_SLEEP_TICKS, 5, 0, 0);
    const i64 t1 = sc(KOS64_SC_UPTIME, 0, 0, 0);
    u64 us = 0;
    check("sleep 5 ticks: the uptime advances by 50 ms or more",
          slept == 0 && t1 - t0 >= 50 && sc(KOS64_SC_UPTIME, (u64)&us, 8, 0) == 0 && us / 1000 >= (u64)t1);
}

/* ---- programs */

/* Its own copy of the image's data: init changes its copy before spawning */
u64 kos64_shared = 0x5EED;
u64 kos64_bss_word;

static i64 private_child(void) {
    const int own = kos64_shared == 0x5EED && kos64_bss_word == 0;
    kos64_shared = 0xBAD;            /* its own page only */
    kos64_bss_word = 0xBAD;
    return own ? 0 : 1;
}

static i64 fault(u64 which) {
    switch (which) {
    case KOS64_FAULT_KERNEL_READ: return *(volatile u64*)0xFFFF800000100000ull;   /* the direct map */
    case KOS64_FAULT_CLI: __asm__ volatile("cli"); break;
    case KOS64_FAULT_INT80: __asm__ volatile("int $0x80"); break;
    case KOS64_FAULT_PORT: { u8 v; __asm__ volatile("inb $0x60, %0" : "=a"(v)); return v; }
    case KOS64_FAULT_WRITE_CODE: *(volatile u8*)KOS64_IMAGE_BASE = 0; break;
    case KOS64_FAULT_UD2: __asm__ volatile("ud2"); break;
    case KOS64_FAULT_STACK_GUARD:
        return *(volatile u64*)(KOS64_STACK_TOP - (KOS64_STACK_PAGES + 1) * 4096ull + 64);
    case KOS64_FAULT_RETURN_STACK:
        __asm__ volatile("movabs $0x0000800000000000, %%rsp; int $0x83; ud2"
                         : : "a"((u64)KOS64_SC_ENCODE(KOS64_SC_ABI_VERSION, KOS64_SC_UPTIME)),
                             "D"(0ull), "S"(0ull), "d"(0ull) : "memory");
        __builtin_unreachable();
    case KOS64_FAULT_YIELD_STACK:
        __asm__ volatile("movabs $0xffff800000000000, %%rsp; int $0x83; ud2"
                         : : "a"((u64)KOS64_SC_ENCODE(KOS64_SC_ABI_VERSION, KOS64_SC_YIELD)),
                             "D"(0ull), "S"(0ull), "d"(0ull) : "memory");
        __builtin_unreachable();
    case KOS64_FAULT_TICK_STACK:
        __asm__ volatile("movabs $0xffff800000000000, %%rsp; 1: pause; jmp 1b" ::: "memory");
        __builtin_unreachable();
    case KOS64_FAULT_RETURN_FLAGS:
        __asm__ volatile("pushfq; orq $0x4000, (%%rsp); popfq; int $0x83; ud2"
                         : : "a"((u64)KOS64_SC_ENCODE(KOS64_SC_ABI_VERSION, KOS64_SC_UPTIME)),
                             "D"(0ull), "S"(0ull), "d"(0ull) : "cc", "memory");
        __builtin_unreachable();
    }
    return 200;                      /* it should never get here */
}

/* The SSE/x87 state survives yields and preemption: load all of it, give
 * the CPU away many times (and spin across clock ticks so the timer takes
 * it too), read it back. Different seeds load different values. */
u64 kos64_fpu_in[32] __attribute__((aligned(16)));
u64 kos64_fpu_out[32] __attribute__((aligned(16)));
u64 kos64_x87_in, kos64_x87_out;
u32 kos64_mxcsr_in, kos64_mxcsr_out;

static i64 fpu_worker(u64 seed) {
    /* A fresh process gets the reset state, not anyone else's */
    const u16 fcw = (u16)(kos64_fresh_env[0] | kos64_fresh_env[1] << 8);
    const u16 ftw = (u16)(kos64_fresh_env[8] | kos64_fresh_env[9] << 8);
    if (kos64_fresh_mxcsr != 0x1F80 || fcw != 0x037F || ftw != 0xFFFF) return 1;
    for (int i = 0; i < 4; ++i)
        if (kos64_fresh_xmm[i]) return 1;
    for (int i = 0; i < 32; ++i) kos64_fpu_in[i] = (seed * 0x9E3779B97F4A7C15ull) ^ ((u64)i << 40) ^ (u64)i;
    kos64_x87_in = 0x4000000000000000ull | (seed << 32);         /* a double, exact in 80 bits */
    kos64_mxcsr_in = 0x1F80u | (u32)((seed & 3) << 13) | (seed & 1 ? 0x8000u : 0);
    __asm__ volatile(
        "ldmxcsr kos64_mxcsr_in(%%rip)\n"
        "movdqa kos64_fpu_in+0(%%rip), %%xmm0\n"
        "movdqa kos64_fpu_in+16(%%rip), %%xmm1\n"
        "movdqa kos64_fpu_in+32(%%rip), %%xmm2\n"
        "movdqa kos64_fpu_in+48(%%rip), %%xmm3\n"
        "movdqa kos64_fpu_in+64(%%rip), %%xmm4\n"
        "movdqa kos64_fpu_in+80(%%rip), %%xmm5\n"
        "movdqa kos64_fpu_in+96(%%rip), %%xmm6\n"
        "movdqa kos64_fpu_in+112(%%rip), %%xmm7\n"
        "movdqa kos64_fpu_in+128(%%rip), %%xmm8\n"
        "movdqa kos64_fpu_in+144(%%rip), %%xmm9\n"
        "movdqa kos64_fpu_in+160(%%rip), %%xmm10\n"
        "movdqa kos64_fpu_in+176(%%rip), %%xmm11\n"
        "movdqa kos64_fpu_in+192(%%rip), %%xmm12\n"
        "movdqa kos64_fpu_in+208(%%rip), %%xmm13\n"
        "movdqa kos64_fpu_in+224(%%rip), %%xmm14\n"
        "movdqa kos64_fpu_in+240(%%rip), %%xmm15\n"
        "fldl kos64_x87_in(%%rip)\n"
        "movl $6, %%r12d\n"
        "1:\n"
        "movl $0x10002, %%eax\n xorl %%edi, %%edi\n xorl %%esi, %%esi\n xorl %%edx, %%edx\n int $0x83\n"
        "movl $0x10024, %%eax\n xorl %%edi, %%edi\n xorl %%esi, %%esi\n xorl %%edx, %%edx\n int $0x83\n"
        "movq %%rax, %%r13\n"
        "2:\n"
        "pause\n"
        "movl $0x10024, %%eax\n xorl %%edi, %%edi\n xorl %%esi, %%esi\n xorl %%edx, %%edx\n int $0x83\n"
        "subq %%r13, %%rax\n"
        "cmpq $25, %%rax\n"
        "jb 2b\n"
        "decl %%r12d\n"
        "jnz 1b\n"
        "fstpl kos64_x87_out(%%rip)\n"
        "stmxcsr kos64_mxcsr_out(%%rip)\n"
        "movdqa %%xmm0, kos64_fpu_out+0(%%rip)\n"
        "movdqa %%xmm1, kos64_fpu_out+16(%%rip)\n"
        "movdqa %%xmm2, kos64_fpu_out+32(%%rip)\n"
        "movdqa %%xmm3, kos64_fpu_out+48(%%rip)\n"
        "movdqa %%xmm4, kos64_fpu_out+64(%%rip)\n"
        "movdqa %%xmm5, kos64_fpu_out+80(%%rip)\n"
        "movdqa %%xmm6, kos64_fpu_out+96(%%rip)\n"
        "movdqa %%xmm7, kos64_fpu_out+112(%%rip)\n"
        "movdqa %%xmm8, kos64_fpu_out+128(%%rip)\n"
        "movdqa %%xmm9, kos64_fpu_out+144(%%rip)\n"
        "movdqa %%xmm10, kos64_fpu_out+160(%%rip)\n"
        "movdqa %%xmm11, kos64_fpu_out+176(%%rip)\n"
        "movdqa %%xmm12, kos64_fpu_out+192(%%rip)\n"
        "movdqa %%xmm13, kos64_fpu_out+208(%%rip)\n"
        "movdqa %%xmm14, kos64_fpu_out+224(%%rip)\n"
        "movdqa %%xmm15, kos64_fpu_out+240(%%rip)\n"
        : : : "rax", "rdi", "rsi", "rdx", "r12", "r13", "memory", "cc");
    for (int i = 0; i < 32; ++i)
        if (kos64_fpu_out[i] != kos64_fpu_in[i]) return 2;
    if (kos64_x87_out != kos64_x87_in) return 3;
    if (kos64_mxcsr_out != kos64_mxcsr_in) return 4;
    return 0;
}

/* A computation that yields often and is preempted: its result must not
 * depend on any of that */
static u64 lcg(u64 seed, int yields) {
    u64 acc = seed;
    for (int i = 0; i < 300; ++i) {
        acc = acc * 6364136223846793005ull + 1442695040888963407ull;
        if (yields && i % 10 == 0) yield();
        if (yields && i % 50 == 0) for (volatile int k = 0; k < 20000; ++k) {}
    }
    return (acc >> 56) & 0xFF;
}

/* Several CPUs (#387): a worker keeps a page of its own, at the same
 * address in every worker, filled with its own values, and checks it each
 * round while the others write theirs, perhaps at the same moment on
 * another CPU. It notes every CPU it is seen running on (CPU_INFO). Exit
 * code: bits 0-6 those CPUs, bit 7 its page was ever wrong. */
u64 kos64_smp_page[512] __attribute__((aligned(4096)));

static u64 smp_value(u64 k, u64 i) { return ((k + 1) * 0x9E3779B97F4A7C15ull) ^ (i * 0x100000001ull); }

static i64 smp_worker(u64 k) {
    u64 seen = 0;
    int wrong = 0;
    for (u64 i = 0; i < 512; ++i) kos64_smp_page[i] = smp_value(k, i);
    const i64 t0 = sc(KOS64_SC_UPTIME, 0, 0, 0);
    for (;;) {
        const i64 info = sc(KOS64_SC_CPU_INFO, 0, 0, 0);
        if (info < 0) return 0xFF;
        if ((info & 0xFFFF) < 7) seen |= 1ull << (info & 0xFFFF);
        for (u64 i = 0; i < 512; ++i) {
            if (kos64_smp_page[i] != smp_value(k, i)) wrong = 1;
            kos64_smp_page[i] = smp_value(k, i);
        }
        if (sc(KOS64_SC_UPTIME, 0, 0, 0) - t0 >= 300) break;   /* 300 ms of work */
    }
    return (i64)(seen | (wrong ? 0x80u : 0u));
}

#define SMP_WORKERS 8

static void smp_checks(void) {
    const i64 info = sc(KOS64_SC_CPU_INFO, 0, 0, 0);
    const u64 online = info > 0 ? (u64)info >> 16 : 0;
    i64 pid[SMP_WORKERS];
    for (u32 k = 0; k < SMP_WORKERS; ++k) pid[k] = spawn(KOS64_PROG_SMP, k);
    u64 seen = 0;
    int all = online > 0, intact = 1;
    for (u32 k = 0; k < SMP_WORKERS; ++k) {
        kos64_wait_t w = {0, 0, 0, 0, 0};
        if (pid[k] <= 0 || wait_for((u64)pid[k], &w) != pid[k] || w.how != KOS64_END_EXITED || w.code == 0xFF) {
            all = 0;
            continue;
        }
        seen |= w.code & 0x7Fu;
        if (w.code & 0x80u) intact = 0;
    }
    const u64 want = online >= 7 ? 0x7Fu : (1ull << online) - 1;
    check("eight processes at once: Ring 3 work seen from Ring 3 on every CPU online", all && seen == want);
    check("each kept its own page at the same address while the others wrote theirs", all && intact);
}

/* ---- init */

static const char* const kFaultName[KOS64_FAULTS] = {
    "reads kernel memory", "runs cli", "uses int $0x80", "reads I/O port 0x60",
    "writes its own code", "runs ud2", "reads below its stack",
    "has an invalid syscall return stack", "has an invalid yielding stack",
    "has an invalid interrupt return stack", "has invalid return flags",
};
static const u32 kFaultVector[KOS64_FAULTS] = {14, 13, 13, 13, 14, 6, 14, 12, 12, 12, 13};
static const u32 kFaultError[KOS64_FAULTS] = {0x5, 0, 0x402, 0, 0x7, 0, 0x4, 0, 0, 0, 0};

static void faults(void) {
    const u64 guard = KOS64_STACK_TOP - (KOS64_STACK_PAGES + 1) * 4096ull + 64;
    const u64 cr2[KOS64_FAULTS] = {0xFFFF800000100000ull, 0, 0, 0, KOS64_IMAGE_BASE, 0, guard, 0, 0, 0, 0};
    for (u32 k = 0; k < KOS64_FAULTS; ++k) {
        kos64_wait_t w = {0, 0, 0, 0, 0};
        const i64 pid = spawn(KOS64_PROG_FAULT, k);
        const i64 got = pid > 0 ? wait_for((u64)pid, &w) : pid;
        line_t l = {{0}, 0};
        put(&l, "a child that ");
        put(&l, kFaultName[k]);
        put(&l, " ends by fault: vector ");
        put_dec(&l, w.code);
        put(&l, ", error ");
        put_hex(&l, w.error);
        if (w.code == 14) {
            put(&l, ", CR2 ");
            put_hex(&l, w.address);
        }
        l.b[l.n] = 0;
        check(l.b, got == pid && w.pid == (u32)pid && w.how == KOS64_END_FAULTED && w.code == kFaultVector[k] &&
                       w.error == kFaultError[k] && w.address == cr2[k]);
    }
}

/* Programs of their own ELF64 files, built with the SDK (#386) */
static void elf_programs(void) {
    kos64_wait_t w = {0, 0, 0, 0, 0};
    i64 pid = spawn(KOS64_SPAWN_ELF + KOS64_ELF_HELLO, 5);
    check("an SDK program (hello64, its own ELF64) writes and exits with 42",
          pid > 1 && wait_for((u64)pid, &w) == pid && w.how == KOS64_END_EXITED && w.code == KOS64_HELLO_CODE);

    /* a crashing ELF program ends alone: a computation running beside it
     * gets its own result */
    const i64 count = spawn(KOS64_PROG_COUNT, 4);
    const i64 crash = spawn(KOS64_SPAWN_ELF + KOS64_ELF_CRASH, 0);
    kos64_wait_t wc = {0, 0, 0, 0, 0}, wn = {0, 0, 0, 0, 0};
    const int crashed = crash > 0 && wait_for((u64)crash, &wc) == crash && wc.how == KOS64_END_FAULTED &&
                        wc.code == 14 && wc.error == 0x4 && wc.address == 0;
    check("an SDK program that reads page 0 ends by #PF (error 0x4, CR2 0x0), alone", crashed);
    check("a process running beside it is not affected (same result as computed alone)",
          count > 0 && wait_for((u64)count, &wn) == count && wn.how == KOS64_END_EXITED && wn.code == lcg(4, 0));

    // The previously merged #640 ABI remains available via IDs 7/8.
    pid = spawn(KOS64_PROG_ELF_HELLO, 37);
    check("ELF64 SDK program writes and exits 37",
          pid > 0 && wait_for((u64)pid, &w) == pid && w.how == KOS64_END_EXITED && w.code == 37);
    pid = spawn(KOS64_PROG_ELF_FAULT, 0);
    check("ELF64 program fault ends only its own process",
          pid > 0 && wait_for((u64)pid, &w) == pid && w.how == KOS64_END_FAULTED && w.code == 6);
    pid = spawn(KOS64_PROG_ELF_HELLO, 37);
    check("ELF64 process after fault has clean BSS and exits 37",
          pid > 0 && wait_for((u64)pid, &w) == pid && w.how == KOS64_END_EXITED && w.code == 37);
    check("spawn of an ELF32 (i386) image: E_FORMAT, nothing runs",
          spawn(KOS64_SPAWN_ELF + KOS64_ELF_I386, 0) == KOS64_SC_E_FORMAT && wait_for(0, &w) == KOS64_SC_E_HANDLE);
    check("spawn of an unknown ELF image, or of the self-test image by number: E_ARGUMENT",
          spawn(KOS64_SPAWN_ELF + KOS64_ELF_IMAGES, 0) == KOS64_SC_E_ARGUMENT &&
              spawn(KOS64_SPAWN_ELF + KOS64_ELF_SELFTEST, 0) == KOS64_SC_E_ARGUMENT &&
              spawn(KOS64_SPAWN_ELF - 1, 0) == KOS64_SC_E_ARGUMENT);
}

static void processes(void) {
    kos64_wait_t w = {0, 0, 0, 0, 0};

    /* private memory */
    kos64_shared = 0xA11CE;
    kos64_bss_word = 0xA11CE;
    i64 pid = spawn(KOS64_PROG_PRIVATE, 0);
    check("a child sees its own copy of the data and bss, not its parent's",
          pid > 1 && wait_for((u64)pid, &w) == pid && w.how == KOS64_END_EXITED && w.code == 0);
    check("the child's writes stay in its own pages", kos64_shared == 0xA11CE && kos64_bss_word == 0xA11CE);

    faults();

    /* SSE/x87 state: two workers with different values, preempted */
    const i64 a = spawn(KOS64_PROG_FPU, 1), b = spawn(KOS64_PROG_FPU, 2);
    kos64_wait_t wa = {0, 0, 0, 0, 0}, wb = {0, 0, 0, 0, 0};
    const int ok_a = a > 0 && wait_for((u64)a, &wa) == a && wa.how == KOS64_END_EXITED;
    const int ok_b = b > 0 && wait_for((u64)b, &wb) == b && wb.how == KOS64_END_EXITED;
    check("a new process starts with the reset FPU state (MXCSR 0x1f80, FCW 0x37f, XMM zero)",
          ok_a && ok_b && wa.code != 1 && wb.code != 1);
    check("XMM0-15, x87 and MXCSR kept across yields and preemption, two processes at once",
          ok_a && ok_b && wa.code == 0 && wb.code == 0);

    /* the same results whatever the switches */
    const i64 c1 = spawn(KOS64_PROG_COUNT, 1), c2 = spawn(KOS64_PROG_COUNT, 2), c3 = spawn(KOS64_PROG_COUNT, 3);
    kos64_wait_t r1 = {0, 0, 0, 0, 0}, r2 = r1, r3 = r1;
    const int done = c1 > 0 && c2 > 0 && c3 > 0 && wait_for((u64)c1, &r1) == c1 && wait_for((u64)c2, &r2) == c2 &&
                     wait_for((u64)c3, &r3) == c3;
    line_t l = {{0}, 0};
    put(&l, "three computations full of yields give ");
    put_hex(&l, r1.code);
    put(&l, " ");
    put_hex(&l, r2.code);
    put(&l, " ");
    put_hex(&l, r3.code);
    put(&l, ", as computed alone");
    l.b[l.n] = 0;
    check(l.b, done && r1.code == lcg(1, 0) && r2.code == lcg(2, 0) && r3.code == lcg(3, 0));

    /* wait for any child: the shorter sleep ends first */
    const i64 s3 = spawn(KOS64_PROG_SLEEP, 5), s1 = spawn(KOS64_PROG_SLEEP, 1);
    kos64_wait_t f1 = {0, 0, 0, 0, 0}, f2 = f1;
    const i64 g1 = wait_for(0, &f1), g2 = wait_for(0, &f2);
    check("wait for any child: the 1-tick sleeper first, then the 5-tick one",
          s1 > 0 && s3 > 0 && g1 == s1 && f1.code == 1 && g2 == s3 && f2.code == 5);

    /* capacity: init and 15 children */
    u32 spawned = 0;
    i64 last = 0;
    while ((last = spawn(KOS64_PROG_SLEEP, 10)) > 0) ++spawned;
    u32 reaped = 0;
    while (wait_for(0, &w) > 0) reaped += w.how == KOS64_END_EXITED && w.code == 10;
    l.n = 0;
    put(&l, "the table holds ");
    put_dec(&l, spawned + 1);
    put(&l, " processes, the next spawn is E_CAPACITY; all ");
    put_dec(&l, reaped);
    put(&l, " reaped");
    l.b[l.n] = 0;
    check(l.b, spawned == 15 && last == KOS64_SC_E_CAPACITY && reaped == 15);

    elf_programs();
    smp_checks();

    /* an orphan: its parent ends first; the kernel reaps it */
    pid = spawn(KOS64_PROG_ORPHAN, 0);
    check("a parent ends without waiting for its child", pid > 0 && wait_for((u64)pid, &w) == pid && w.code == 0);
    check("the orphan is not this process's child", wait_for(0, &w) == KOS64_SC_E_HANDLE);
}

static i64 init(void) {
    line_t l = {{0}, 0};
    put(&l, "init: pid 1 in Ring 3, x86-64 ABI version ");
    put_dec(&l, (u64)kos64_syscall3(0, 0, 0, 0));
    put(&l, "\n");
    flush(&l);
    abi_checks();
    processes();
    put(&l, "init: ");
    put_dec(&l, g_passed);
    put(&l, " checks passed, ");
    put_dec(&l, g_failed);
    put(&l, " failed\n");
    flush(&l);
    return g_failed ? 1 : 0;
}

i64 kos64_main(u64 program, u64 arg) {
    switch (program) {
    case KOS64_PROG_INIT: return init();
    case KOS64_PROG_FPU: return fpu_worker(arg);
    case KOS64_PROG_PRIVATE: return private_child();
    case KOS64_PROG_FAULT: return fault(arg);
    case KOS64_PROG_SLEEP:
        if (arg) sc(KOS64_SC_SLEEP_TICKS, arg, 0, 0);
        return (i64)(arg & 0xFF);
    case KOS64_PROG_COUNT: return (i64)lcg(arg, 1);
    case KOS64_PROG_ORPHAN: return spawn(KOS64_PROG_SLEEP, 20) > 0 ? 0 : 1;
    case KOS64_PROG_SMP: return smp_worker(arg);
    }
    return 255;
}
