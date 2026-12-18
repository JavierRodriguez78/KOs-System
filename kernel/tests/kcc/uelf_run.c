/* Runs a Ring 3 program built by kcc (.uelf) on Linux, for the host tests.
 *
 *   uelf_run [--root DIR] [--cwd PATH] [--frames DIR] [--wav FILE] [--close-after N]
 *            PROGRAM.uelf [ARGS...]
 *
 * The segments are mapped at their addresses and the stack is built as the
 * KOs loader builds it. Each `int 0x83` traps (#GP becomes SIGSEGV here); the
 * handler does what the kernel does for that system call and steps over the
 * instruction. Paths are looked up under --root (default: the current
 * directory stands for /). --frames writes each presented frame as a PPM,
 * --wav the audio written.
 *
 * The runner itself is a 64-bit Linux program (no 32-bit C library is
 * needed): it maps the program below 4 GiB and far-jumps to it through the
 * 32-bit user code segment; the signal handler runs in 64-bit mode and
 * sigreturn goes back to 32-bit code. */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#define LIBC__STDINT_H              /* glibc's types instead of KOs's */
#include <kos/user_syscall.h>
#include <kos/gfx.h>
#include <kos/audio.h>

#define PROGRAM_BASE 0x01000000u
#define PROGRAM_END  0x02000000u
#define STACK_SIZE   (64u * 1024u)

static const char* g_root = ".";
static char g_cwd[KOS_SC_CWD_CAPACITY] = "/";
static const char* g_frames;
static FILE* g_wav;
static uint32_t g_wav_frames;
static int g_frame_no;
static int g_close_after;
/* --trace FILE --trace-frames N: single-steps the program over N frames
   (from the second present on) and writes how often each code byte began
   an instruction: one 32-bit count per byte from the start of the program */
static const char* g_trace_file;
static int g_trace_frames;
static uint32_t* g_trace;
static uint32_t g_trace_size;
static int g_trace_on;
/* --profile FILE: the program's eip (4 bytes each) every 100 us of processor
   time; with --by-instructions, every 20000 instructions it executes (the
   cost under an emulator follows instructions more than time). At the end
   the user-mode instructions the run took are printed. */
static FILE* g_profile;
static int g_by_insn;
static unsigned long g_event;
/* --dump HEXADDR LEN FILE: the program's memory there, written at the end (kcc -P counters) */
static uint32_t g_dump_at, g_dump_len;
static const char* g_dump_file;            /* --event HEX: a raw processor event instead (81d0 loads, 82d0 stores) */
static int g_insn_fd = -1;
static void on_prof(int sig, siginfo_t* info, void* ctx) {
    (void)sig; (void)info;
    const ucontext_t* uc = (const ucontext_t*)ctx;
    const uint32_t eip = (uint32_t)uc->uc_mcontext.gregs[REG_RIP];
    if (g_profile && eip >= 0x01000000u && eip < 0x02000000u) fwrite(&eip, 4, 1, g_profile);
}
static struct timespec g_start;
static FILE* g_files[KOS_SC_HANDLE_LIMIT + 3];

static void die(const char* what) { fprintf(stderr, "uelf_run: %s\n", what); exit(126); }

static uint64_t uptime_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)(t.tv_sec - g_start.tv_sec) * 1000000u + (uint64_t)((t.tv_nsec - g_start.tv_nsec) / 1000);
}

static int host_path(const char* path, char* out, size_t cap) {
    char abs[1024];
    if (path[0] == '/') snprintf(abs, sizeof(abs), "%s", path);
    else snprintf(abs, sizeof(abs), "%s/%s", strcmp(g_cwd, "/") ? g_cwd : "", path);
    return snprintf(out, cap, "%s%s", g_root, abs) < (int)cap;
}

static void wav_header(uint32_t frames) {
    uint32_t data = frames * 4u;
    uint8_t h[44] = {'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,2,0,
                     0x80,0xBB,0,0, 0x00,0xEE,0x02,0, 4,0,16,0,'d','a','t','a',0,0,0,0};
    uint32_t riff = data + 36u;
    memcpy(h + 4, &riff, 4);
    memcpy(h + 40, &data, 4);
    fseek(g_wav, 0, SEEK_SET);
    fwrite(h, 1, 44, g_wav);
    fseek(g_wav, 0, SEEK_END);
}

static void finish(int code) {
    fflush(stdout);
    if (g_wav) { wav_header(g_wav_frames); fclose(g_wav); }
    if (g_profile) fclose(g_profile);
    if (g_trace_file) {
        FILE* f = fopen(g_trace_file, "wb");
        if (f) { fwrite(g_trace, 4, g_trace_size, f); fclose(f); }
    }
    if (g_dump_file) {
        FILE* f = fopen(g_dump_file, "wb");
        if (f) { fwrite((const void*)(uintptr_t)g_dump_at, 1, g_dump_len, f); fclose(f); }
    }
    if (g_insn_fd >= 0) {
        long long n = 0;
        if (read(g_insn_fd, &n, sizeof n) == (ssize_t)sizeof n)
            fprintf(stderr, g_event ? "uelf_run: %lld events in user mode\n" : "uelf_run: %lld instructions in user mode\n", n);
    }
    _exit(code);
}

/* The system calls, as kernel/src/lib (user_file_io, user_media) answer them. */
static int32_t syscall83(uint32_t eax, uint32_t a, uint32_t b, uint32_t c) {
    uint32_t op = eax & 0xFFFFu;
    if ((eax >> 16) != KOS_SC_ABI_VERSION && op) return KOS_SC_E_VERSION;
    switch (op) {
        case KOS_SC_DISCOVER: return KOS_SC_ABI_VERSION;
        case KOS_SC_YIELD: return 0;
        case KOS_SC_CONSOLE_WRITE:
            if (a != KOS_SC_STDOUT || c > KOS_SC_MAX_WRITE) return KOS_SC_E_ARGUMENT;
            fwrite((const void*)(uintptr_t)b, 1, c, stdout);
            return (int32_t)c;
        case KOS_SC_CONSOLE_READ: return KOS_SC_E_AGAIN;
        case KOS_SC_EXIT: finish((int)(a & 255u)); return 0;
        case KOS_SC_PROCESS_INFO: {
            kos_user_process_info_t* p = (kos_user_process_info_t*)(uintptr_t)a;
            if (b != sizeof(*p)) return KOS_SC_E_ARGUMENT;
            memset(p, 0, sizeof(*p));
            p->size = sizeof(*p); p->pid = 1;
            snprintf(p->cwd, sizeof(p->cwd), "%s", g_cwd);
            return 0;
        }
        case KOS_SC_FILE_OPEN: {
            char path[1100];
            if (!host_path((const char*)(uintptr_t)a, path, sizeof(path))) return KOS_SC_E_TOO_LONG;
            int h = 3;
            while (h < KOS_SC_HANDLE_LIMIT + 3 && g_files[h]) ++h;
            if (h == KOS_SC_HANDLE_LIMIT + 3) return KOS_SC_E_CAPACITY;
            if (b == KOS_SC_OPEN_READ) g_files[h] = fopen(path, "rb");
            else if (b == KOS_SC_OPEN_APPEND) g_files[h] = fopen(path, "ab");
            else return KOS_SC_E_UNSUPPORTED;
            return g_files[h] ? h : KOS_SC_E_NOT_FOUND;
        }
        case KOS_SC_FILE_READ: case KOS_SC_FILE_WRITE: {
            if (a < 3 || a >= KOS_SC_HANDLE_LIMIT + 3 || !g_files[a]) return KOS_SC_E_HANDLE;
            if (c > KOS_SC_IO_BYTES) c = KOS_SC_IO_BYTES;
            void* p = (void*)(uintptr_t)b;
            size_t n = op == KOS_SC_FILE_READ ? fread(p, 1, c, g_files[a]) : fwrite(p, 1, c, g_files[a]);
            return (int32_t)n;
        }
        case KOS_SC_FILE_CLOSE:
            if (a < 3 || a >= KOS_SC_HANDLE_LIMIT + 3 || !g_files[a]) return KOS_SC_E_HANDLE;
            fclose(g_files[a]); g_files[a] = 0;
            return 0;
        case KOS_SC_MEDIA_FEATURES: return 3;
        case KOS_SC_GFX_OPEN: return 1;
        case KOS_SC_GFX_CLOSE: return 0;
        case KOS_SC_GFX_EVENT:
            /* --close-after N: the window is closed once N frames are shown */
            if (g_close_after && g_frame_no >= g_close_after) {
                uint32_t* e = (uint32_t*)(uintptr_t)b;
                for (int i = 0; i < 8; ++i) e[i] = 0;
                e[0] = KOS_GFX_EVENT_CLOSE; e[1] = a;
                return 1;
            }
            return 0;
        case KOS_SC_GFX_PRESENT: {
            /* kos_gfx_surface_t as the 32-bit program lays it out: seven words */
            const uint32_t* w = (const uint32_t*)(uintptr_t)b;
            const struct { uint32_t width, height, stride; const uint8_t* pixels; } sf =
                { w[2], w[3], w[4], (const uint8_t*)(uintptr_t)w[6] };
            const __typeof__(sf)* s = &sf;
            ++g_frame_no;
            if (g_trace_file) g_trace_on = g_frame_no >= 2 && g_frame_no < 2 + g_trace_frames;
            if (g_frames) {
                char name[1100];
                snprintf(name, sizeof(name), "%s/frame%04d.ppm", g_frames, g_frame_no);
                FILE* f = fopen(name, "wb");
                if (f) {
                    fprintf(f, "P6\n%u %u\n255\n", s->width, s->height);
                    for (uint32_t y = 0; y < s->height; ++y)
                        for (uint32_t x = 0; x < s->width; ++x) {
                            uint32_t p = ((const uint32_t*)((const uint8_t*)s->pixels + y * s->stride))[x];
                            uint8_t rgb[3] = {(uint8_t)(p >> 16), (uint8_t)(p >> 8), (uint8_t)p};
                            fwrite(rgb, 1, 3, f);
                        }
                    fclose(f);
                }
            }
            return 0;
        }
        case KOS_SC_AUDIO_OPEN: return 1;
        case KOS_SC_AUDIO_CLOSE: return 0;
        case KOS_SC_AUDIO_WRITE:
            if (g_wav) { fwrite((const void*)(uintptr_t)b, 4, c, g_wav); g_wav_frames += c; }
            return (int32_t)c;
        case KOS_SC_AUDIO_STATUS: {
            kos_audio_status_t* s = (kos_audio_status_t*)(uintptr_t)b;
            memset(s, 0, sizeof(*s));
            s->struct_size = sizeof(*s);
            s->state = KOS_AUDIO_STATE_PLAYING;
            s->free_frames = 8192;
            return 0;
        }
#ifdef KOS_SC_UPTIME
        case KOS_SC_UPTIME: {
            uint64_t us = uptime_us();
            if (a) {
                uint32_t* p = (uint32_t*)(uintptr_t)a;
                if (b != 8) return KOS_SC_E_ARGUMENT;
                p[0] = (uint32_t)us; p[1] = (uint32_t)(us >> 32);
            }
            return (int32_t)(uint32_t)(us / 1000u & 0x7FFFFFFFu);
        }
#endif
        default: return KOS_SC_E_OPERATION;
    }
}

static void on_fault(int sig, siginfo_t* info, void* ctx) {
    ucontext_t* uc = (ucontext_t*)ctx;
    greg_t* r = uc->uc_mcontext.gregs;
    const uint8_t* ip = (const uint8_t*)(uintptr_t)(uint32_t)r[REG_RIP];
    if (sig == SIGTRAP) {                       /* a step of --trace */
        const uint32_t at = (uint32_t)r[REG_RIP] - PROGRAM_BASE;
        if (at < g_trace_size) ++g_trace[at];
        if (!g_trace_on) r[REG_EFL] &= ~0x100;
        return;
    }
    if (sig == SIGSEGV && ip[0] == 0xCD && ip[1] == KOS_SC_VECTOR) {
        r[REG_RAX] = (uint32_t)syscall83((uint32_t)r[REG_RAX], (uint32_t)r[REG_RBX], (uint32_t)r[REG_RCX], (uint32_t)r[REG_RDX]);
        r[REG_RIP] += 2;
        if (g_trace_on) r[REG_EFL] |= 0x100;    /* trap after each instruction */
        return;
    }
    fprintf(stderr, "uelf_run: signal %d at eip %08x (address %p)\n", sig, (unsigned)r[REG_RIP], info->si_addr);
    fflush(stdout);
    _exit(128 + sig);
}

static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }

int main(int argc, char** argv) {
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1] == '-'; i += 2) {
        if (i + 1 >= argc) die("option without a value");
        if (!strcmp(argv[i], "--root")) g_root = argv[i + 1];
        else if (!strcmp(argv[i], "--cwd")) snprintf(g_cwd, sizeof(g_cwd), "%s", argv[i + 1]);
        else if (!strcmp(argv[i], "--frames")) g_frames = argv[i + 1];
        else if (!strcmp(argv[i], "--close-after")) g_close_after = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--profile")) g_profile = fopen(argv[i + 1], "wb");
        else if (!strcmp(argv[i], "--by-instructions")) { g_by_insn = 1; --i; }
        else if (!strcmp(argv[i], "--event")) g_event = strtoul(argv[i + 1], 0, 16);
        else if (!strcmp(argv[i], "--trace")) g_trace_file = argv[i + 1];
        else if (!strcmp(argv[i], "--trace-frames")) g_trace_frames = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--dump") && i + 3 < argc) {
            g_dump_at = (uint32_t)strtoul(argv[i + 1], 0, 16); g_dump_len = (uint32_t)strtoul(argv[i + 2], 0, 0);
            g_dump_file = argv[i + 3]; i += 2;
        }
        else if (!strcmp(argv[i], "--wav")) {
            g_wav = fopen(argv[i + 1], "w+b");
            if (!g_wav) die("cannot write the WAV");
            wav_header(0);
        } else die("unknown option");
    }
    if (i >= argc) die("usage: uelf_run [--root DIR] [--cwd PATH] [--frames DIR] [--wav FILE] PROGRAM.uelf [ARGS...]");
    FILE* f = fopen(argv[i], "rb");
    if (!f) die("cannot open the program");
    const size_t cap = 16u << 20;
    uint8_t* image = malloc(cap);       /* not in .bss: that may reach the program's window */
    if (!image) die("out of memory");
    size_t size = fread(image, 1, cap, f);
    fclose(f);
    if (size < 52 || memcmp(image, "\x7F" "ELF", 4) || image[4] != 1 || rd16(image + 18) != 3) die("not an i386 ELF32");
    uint32_t entry = rd32(image + 24), phoff = rd32(image + 28);
    uint16_t phnum = rd16(image + 44);
    for (uint16_t k = 0; k < phnum; ++k) {
        const uint8_t* ph = image + phoff + k * 32u;
        if (rd32(ph) != 1) continue;
        uint32_t off = rd32(ph + 4), va = rd32(ph + 8), filesz = rd32(ph + 16), memsz = rd32(ph + 20);
        if (va < PROGRAM_BASE || va + memsz > PROGRAM_END - STACK_SIZE - 4096 || off + filesz > size) die("segment outside the program window");
        uint32_t first = va & ~4095u, last = (va + memsz + 4095u) & ~4095u;
        void* m = mmap((void*)(uintptr_t)first, last - first, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (m == MAP_FAILED) die("cannot map a segment (overlap?)");
        memcpy((void*)(uintptr_t)va, image + off, filesz);
    }
    uint8_t* stack = mmap((void*)(uintptr_t)(PROGRAM_END - STACK_SIZE), STACK_SIZE, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (stack == MAP_FAILED) die("cannot map the stack");
    /* argc, argv[], NULL, envp NULL, AT_NULL; the strings above them */
    int pargc = argc - i;
    uint32_t sp = PROGRAM_END;
    uint32_t ptrs[64];
    for (int k = pargc - 1; k >= 0; --k) {
        size_t n = strlen(argv[i + k]) + 1;
        sp -= (uint32_t)n;
        memcpy((void*)(uintptr_t)sp, argv[i + k], n);
        ptrs[k] = sp;
    }
    sp &= ~15u;
    uint32_t words = (uint32_t)pargc + 5u;
    sp -= words * 4u;
    sp &= ~15u;
    uint32_t* w = (uint32_t*)(uintptr_t)sp;
    w[0] = (uint32_t)pargc;
    for (int k = 0; k < pargc; ++k) w[1 + k] = ptrs[k];
    w[1 + pargc] = 0; w[2 + pargc] = 0; w[3 + pargc] = 0; w[4 + pargc] = 0;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGILL, &sa, 0);
    sigaction(SIGFPE, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    if (g_trace_file) {
        if (!g_trace_frames) g_trace_frames = 1;
        g_trace_size = 1u << 20;                /* the first MiB of the program: its code */
        g_trace = calloc(g_trace_size, 4);
        sigaction(SIGTRAP, &sa, 0);
    }
    {
        /* counting (and with --by-instructions sampling) the instructions */
        struct perf_event_attr pa;
        memset(&pa, 0, sizeof pa);
        pa.type = g_event ? PERF_TYPE_RAW : PERF_TYPE_HARDWARE;
        pa.size = sizeof pa;
        pa.config = g_event ? g_event : PERF_COUNT_HW_INSTRUCTIONS;
        pa.exclude_kernel = 1;
        pa.exclude_hv = 1;
        if (g_profile && g_by_insn) { pa.sample_period = 20000; pa.wakeup_events = 1; pa.precise_ip = 2; }
        g_insn_fd = (int)syscall(SYS_perf_event_open, &pa, 0, -1, -1, 0);
        if (g_insn_fd < 0 && pa.precise_ip) {    /* no precise sampling here: the eip a little after */
            pa.precise_ip = 0;
            g_insn_fd = (int)syscall(SYS_perf_event_open, &pa, 0, -1, -1, 0);
        } else if (pa.precise_ip) fprintf(stderr, "uelf_run: precise sampling\n");
        if (g_insn_fd >= 0 && g_profile && g_by_insn) {
            struct sigaction sp;
            memset(&sp, 0, sizeof(sp));
            sp.sa_sigaction = on_prof;
            sp.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
            sigaction(SIGIO, &sp, 0);
            fcntl(g_insn_fd, F_SETFL, O_ASYNC);
            fcntl(g_insn_fd, F_SETSIG, SIGIO);
            fcntl(g_insn_fd, F_SETOWN, getpid());
        }
    }
    if (g_profile && !g_by_insn) {
        struct sigaction sp;
        memset(&sp, 0, sizeof(sp));
        sp.sa_sigaction = on_prof;
        sp.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
        sigaction(SIGPROF, &sp, 0);
        struct itimerval it = {{0, 100}, {0, 100}};
        setitimer(ITIMER_PROF, &it, 0);
    }
    /* the handler gets its own stack: the program's is only 64 KiB */
    static uint8_t altstack[256 * 1024];
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof(altstack), .ss_flags = 0 };
    sigaltstack(&ss, 0);
    clock_gettime(CLOCK_MONOTONIC, &g_start);
    /* far return into the 32-bit user code segment (0x23), with the 32-bit
       data segment in ds/es; the stack pointer becomes the program's */
    uint64_t frame = (uint64_t)sp - 16u;
    ((uint64_t*)(uintptr_t)frame)[0] = entry;
    ((uint64_t*)(uintptr_t)frame)[1] = 0x23;
    __asm__ volatile("movl $0x2b, %%eax\n\t"
                     "movl %%eax, %%ds\n\t"
                     "movl %%eax, %%es\n\t"
                     "movq %0, %%rsp\n\t"
                     "xorl %%ebp, %%ebp\n\t"
                     "lretq"
                     :: "r"(frame) : "rax", "memory");
    return 0;
}
