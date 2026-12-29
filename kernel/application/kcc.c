/*
 * kcc - a small C compiler that runs on KOs.
 *
 *   kcc [-o OUT] [-D NAME[=VAL]] [-v] FILE.c...
 *
 * Compiles C straight to an i386 ELF executable for KOs (one segment at
 * 0x01000000), with no assembler or linker. Every program gets the C library
 * in kcc_rt.c (printf, scanf, strings, malloc, FILE, ...), which is compiled
 * together with it. The output goes next to the first source file
 * (hello.c -> hello.elf) and is run with ./hello. /bin is refused: it holds
 * the system's programs.
 *
 * Supported: char/short/int/long (32-bit), signed/unsigned, pointers, arrays,
 * struct/union, enum, typedef, function pointers, variadic functions,
 * initializers, static locals, goto, switch, and a preprocessor with
 * #include "file", #define (also with parameters and #), #if/#ifdef.
 * Not supported: floating point, long long, bit-fields, passing or returning
 * structs by value, designated initializers.
 *
 * Design: tokens are fully preprocessed into an array, then a recursive
 * descent parser builds a typed tree per expression and emits x86 code for
 * each statement as it goes (value in eax, temporaries on the stack).
 */
#ifdef KCC_HOST_IO
/* host tests (kernel/tests/kcc): the same compiler with Linux file I/O */
#include KCC_HOST_IO
#else
#include <lib/libc/stdio.h>
#include <lib/libc/stdint.h>
#ifdef KOS_KCC_USER_COMPILER
#include "../user/kcc_io.h"
#endif
#endif

typedef unsigned int u32;
typedef unsigned char u8;

/* ------------------------------------------------------------------ */
/* Limits and pools (all static: they live in the program's bss)       */
/* ------------------------------------------------------------------ */
#ifdef KOS_KCC_USER_COMPILER
/* Ring 3 profile: everything is in the program's bss, inside the 16 MiB
   user window (kernel/docs/ring3.md), about 10 MiB in all. Ceniza, the
   largest example, uses about two thirds of the tokens. */
#define MAX_FILES     64
#define FILE_POOL     (640 * 1024)
#define STR_POOL      (256 * 1024)
#define MAX_TOKS      80000
#define MAX_MACRO_BUFFER 4096
#define MAX_IDENTS    16384
#define MAX_MACROS    1536
#define MAX_MTOKS     6000
#define MAX_PB        4096
#define MAX_HS        12000
#define MAX_TYPES     10000
#define MAX_MEMBERS   4000
#define MAX_SYMS      8000
#define MAX_SCOPE     8192
#define MAX_NODES     16000
#define MAX_INITS     12000
#define MAX_CODE      (768 * 1024)
#define MAX_DATA      (256 * 1024)
#define MAX_FIX       20000
#else
#define MAX_FILES     64
#define FILE_POOL     (512 * 1024)
#define STR_POOL      (256 * 1024)
#define MAX_TOKS      60000
#define MAX_MACRO_BUFFER 4096
#define MAX_IDENTS    16384
#define MAX_MACROS    2048
#define MAX_MTOKS     12000
#define MAX_PB        4096
#define MAX_HS        60000
#define MAX_TYPES     12000
#define MAX_MEMBERS   6000
#define MAX_SYMS      8000
#define MAX_SCOPE     8192
#define MAX_NODES     30000
#define MAX_INITS     30000
#define MAX_CODE      (512 * 1024)
#define MAX_DATA      (256 * 1024)
#define MAX_FIX       60000

#endif

#define LOAD_BASE     0x01000000u
#define CODE_OFF      0x80u

/* ------------------------------------------------------------------ */
/* setjmp/longjmp, to leave the compiler at the first error            */
/* ------------------------------------------------------------------ */
#ifdef KCC_HOST_IO
#include <setjmp.h>
typedef jmp_buf jb_t;
#define kcc_setjmp(b) setjmp(*(b))
#define kcc_longjmp(b, v) longjmp(*(b), v)
#else
typedef struct { u32 ebx, esi, edi, ebp, esp, eip; } jb_t;
int kcc_setjmp(jb_t* b) __attribute__((returns_twice));
void kcc_longjmp(jb_t* b, int v) __attribute__((noreturn));
__asm__(
    ".text\n"
    ".globl kcc_setjmp\n"
    "kcc_setjmp:\n"
    "  movl 4(%esp), %eax\n"
    "  movl %ebx, 0(%eax)\n"
    "  movl %esi, 4(%eax)\n"
    "  movl %edi, 8(%eax)\n"
    "  movl %ebp, 12(%eax)\n"
    "  leal 4(%esp), %ecx\n"
    "  movl %ecx, 16(%eax)\n"
    "  movl (%esp), %ecx\n"
    "  movl %ecx, 20(%eax)\n"
    "  xorl %eax, %eax\n"
    "  ret\n"
    ".globl kcc_longjmp\n"
    "kcc_longjmp:\n"
    "  movl 4(%esp), %edx\n"
    "  movl 8(%esp), %eax\n"
    "  movl 0(%edx), %ebx\n"
    "  movl 4(%edx), %esi\n"
    "  movl 8(%edx), %edi\n"
    "  movl 12(%edx), %ebp\n"
    "  movl 16(%edx), %esp\n"
    "  jmp *20(%edx)\n");
#endif
static jb_t g_err_jb;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */
static int k_strlen(const char* s) { int n = 0; while (s[n]) ++n; return n; }
static void k_memcpy(void* d, const void* s, int n) { u8* a = (u8*)d; const u8* b = (const u8*)s; while (n-- > 0) *a++ = *b++; }
static void k_memset(void* d, int v, int n) { u8* a = (u8*)d; while (n-- > 0) *a++ = (u8)v; }
static int k_memeq(const char* a, const char* b, int n) { while (n-- > 0) if (*a++ != *b++) return 0; return 1; }
static int k_streq(const char* a, const char* b) { while (*a && *a == *b) { ++a; ++b; } return *a == *b; }

static char g_obuf[512];
static int g_olen;
static void oflush(void) { if (g_olen) { g_obuf[g_olen] = 0; kos_puts((const int8_t*)g_obuf); g_olen = 0; } }
static void ochar(int c) { if (g_olen >= 500) oflush(); g_obuf[g_olen++] = (char)c; }
static void ostr(const char* s) { while (*s) ochar(*s++); }
static void onstr(const char* s, int n) { while (n-- > 0) ochar(*s++); }
static void oint(int v) {
    char b[12]; int n = 0; u32 u = v < 0 ? (u32)0 - (u32)v : (u32)v;
    if (v < 0) ochar('-');
    do { b[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n) ochar(b[--n]);
}

/* ------------------------------------------------------------------ */
/* Tokens                                                              */
/* ------------------------------------------------------------------ */
enum { T_EOF, T_ID, T_NUM, T_STR, T_P };
enum {
    P_ARROW = 256, P_INC, P_DEC, P_SHL, P_SHR, P_LE, P_GE, P_EQ, P_NE, P_LAND, P_LOR,
    P_ADDEQ, P_SUBEQ, P_MULEQ, P_DIVEQ, P_MODEQ, P_ANDEQ, P_OREQ, P_XOREQ, P_SHLEQ, P_SHREQ,
    P_ELLIPSIS, P_HASHHASH
};
static const struct { const char* s; int id; } g_puncts[] = {
    {"<<=", P_SHLEQ}, {">>=", P_SHREQ}, {"...", P_ELLIPSIS},
    {"->", P_ARROW}, {"++", P_INC}, {"--", P_DEC}, {"<<", P_SHL}, {">>", P_SHR},
    {"<=", P_LE}, {">=", P_GE}, {"==", P_EQ}, {"!=", P_NE}, {"&&", P_LAND}, {"||", P_LOR},
    {"+=", P_ADDEQ}, {"-=", P_SUBEQ}, {"*=", P_MULEQ}, {"/=", P_DIVEQ}, {"%=", P_MODEQ},
    {"&=", P_ANDEQ}, {"|=", P_OREQ}, {"^=", P_XOREQ}, {"##", P_HASHHASH}, {0, 0}
};

typedef struct Tok {
    int id;              /* identifier id or punctuator */
    int val;             /* number (the low 32 bits of a long long one) */
    const char* str;     /* string literal bytes */
    int len;
    const char* pos;     /* source text */
    int slen;
    int line;
    short kind;
    short file;
    unsigned short hs;   /* macro hide set */
    u8 bol, space, uns;
    u8 ll;               /* long long constant: the value is in u64 */
    u8 fp;               /* floating constant: 1 float, 2 double; the value is in fv */
    union { unsigned long long u64; double fv; };
} Tok;

enum {
    KW_NONE, KW_VOID, KW_CHAR, KW_SHORT, KW_INT, KW_LONG, KW_SIGNED, KW_UNSIGNED, KW_BOOL,
    KW_FLOAT, KW_DOUBLE, KW_STRUCT, KW_UNION, KW_ENUM, KW_TYPEDEF, KW_STATIC, KW_EXTERN,
    KW_CONST, KW_VOLATILE, KW_INLINE, KW_REGISTER, KW_AUTO, KW_RESTRICT,
    KW_IF, KW_ELSE, KW_WHILE, KW_DO, KW_FOR, KW_RETURN, KW_BREAK, KW_CONTINUE,
    KW_SWITCH, KW_CASE, KW_DEFAULT, KW_SIZEOF, KW_GOTO,
    KW_VA_START, KW_VA_ARG, KW_VA_END, KW_EXIT,
    KW_STATIC_ASSERT, KW_ATTRIBUTE, KW_EXTENSION,
    KW_B_FIRST, KW_B_SQRT = KW_B_FIRST, KW_B_SQRTF, KW_B_FABS, KW_B_FABSF, KW_B_SIN, KW_B_COS,
    KW_B_ATAN2, KW_B_UDIV64, KW_B_UMOD64, KW_B_SYSCALL, KW_B_LAST
};
static const struct { const char* s; int kw; } g_keywords[] = {
    {"void", KW_VOID}, {"char", KW_CHAR}, {"short", KW_SHORT}, {"int", KW_INT}, {"long", KW_LONG},
    {"signed", KW_SIGNED}, {"unsigned", KW_UNSIGNED}, {"_Bool", KW_BOOL}, {"float", KW_FLOAT},
    {"double", KW_DOUBLE}, {"struct", KW_STRUCT}, {"union", KW_UNION}, {"enum", KW_ENUM},
    {"typedef", KW_TYPEDEF}, {"static", KW_STATIC}, {"extern", KW_EXTERN}, {"const", KW_CONST},
    {"volatile", KW_VOLATILE}, {"inline", KW_INLINE}, {"__inline", KW_INLINE},
    {"register", KW_REGISTER}, {"auto", KW_AUTO}, {"restrict", KW_RESTRICT},
    {"if", KW_IF}, {"else", KW_ELSE}, {"while", KW_WHILE}, {"do", KW_DO}, {"for", KW_FOR},
    {"return", KW_RETURN}, {"break", KW_BREAK}, {"continue", KW_CONTINUE}, {"switch", KW_SWITCH},
    {"case", KW_CASE}, {"default", KW_DEFAULT}, {"sizeof", KW_SIZEOF}, {"goto", KW_GOTO},
    {"__builtin_va_start", KW_VA_START}, {"__builtin_va_arg", KW_VA_ARG},
    {"__builtin_va_end", KW_VA_END}, {"__builtin_exit", KW_EXIT},
    {"_Static_assert", KW_STATIC_ASSERT}, {"__attribute__", KW_ATTRIBUTE}, {"__attribute", KW_ATTRIBUTE},
    {"__extension__", KW_EXTENSION},
    {"__builtin_sqrt", KW_B_SQRT}, {"__builtin_sqrtf", KW_B_SQRTF}, {"__builtin_fabs", KW_B_FABS},
    {"__builtin_fabsf", KW_B_FABSF}, {"__builtin_sin", KW_B_SIN}, {"__builtin_cos", KW_B_COS},
    {"__builtin_atan2", KW_B_ATAN2}, {"__builtin_udiv64_32", KW_B_UDIV64},
    {"__builtin_umod64_32", KW_B_UMOD64}, {"__builtin_kos_syscall", KW_B_SYSCALL}, {0, 0}
};

struct Sym;
typedef struct Ident {
    const char* s;
    int len;
    int hnext;
    int kw;
    int macro;           /* macro index + 1 */
    struct Sym* sym;     /* innermost visible ordinary symbol */
    struct Sym* tag;     /* innermost visible struct/union/enum tag */
} Ident;
static Ident g_idents[MAX_IDENTS];
static int g_nidents = 1;
static int g_htab[8192];

static int intern(const char* s, int len) {
    u32 h = 2166136261u;
    for (int i = 0; i < len; ++i) h = (h ^ (u8)s[i]) * 16777619u;
    h &= 8191;
    for (int i = g_htab[h]; i; i = g_idents[i].hnext)
        if (g_idents[i].len == len && k_memeq(g_idents[i].s, s, len)) return i;
    if (g_nidents >= MAX_IDENTS) { ostr("kcc: too many identifiers\n"); kcc_longjmp(&g_err_jb, 1); }
    int id = g_nidents++;
    g_idents[id].s = s; g_idents[id].len = len; g_idents[id].hnext = g_htab[h]; g_htab[h] = id;
    return id;
}
static int intern_c(const char* s) { return intern(s, k_strlen(s)); }

/* ------------------------------------------------------------------ */
/* Source files                                                        */
/* ------------------------------------------------------------------ */
typedef struct { char name[160]; const char* buf; int len; } SrcFile;
static SrcFile g_files[MAX_FILES];
static int g_nfiles;
static char g_filepool[FILE_POOL];
static int g_filepool_used;
static char g_strpool[STR_POOL];
static int g_strpool_used;

static Tok g_toks[MAX_TOKS];
static int g_ntoks;
static int tp;                            /* parser position */

/* Errors ------------------------------------------------------------ */
static void show_location(const Tok* t) {
    if (!t || t->file < 0 || t->file >= g_nfiles) return;
    const SrcFile* f = &g_files[t->file];
    ostr(f->name); ochar(':'); oint(t->line); ostr(": ");
}
static void show_line(const Tok* t) {
    if (!t || t->file < 0 || t->file >= g_nfiles || !t->pos) return;
    const SrcFile* f = &g_files[t->file];
    if (t->pos < f->buf || t->pos > f->buf + f->len) return;
    const char* ls = t->pos;
    while (ls > f->buf && ls[-1] != '\n') --ls;
    const char* le = t->pos;
    while (le < f->buf + f->len && *le != '\n') ++le;
    ostr("  "); onstr(ls, (int)(le - ls)); ochar('\n');
    ostr("  ");
    for (const char* p = ls; p < t->pos; ++p) ochar(*p == '\t' ? '\t' : ' ');
    ostr("^\n");
}
static void error3(const Tok* t, const char* a, const char* b, const char* c) {
    show_location(t);
    ostr("error: "); ostr(a); if (b) ostr(b); if (c) ostr(c); ochar('\n');
    show_line(t);
    oflush();
    kcc_longjmp(&g_err_jb, 1);
}
static void error_at(const Tok* t, const char* msg) { error3(t, msg, 0, 0); }
static const char* ident_str(int id) {
    static char buf[4][80];
    static int k;
    char* b = buf[k++ & 3];
    int n = g_idents[id].len; if (n > 78) n = 78;
    k_memcpy(b, g_idents[id].s, n); b[n] = 0;
    return b;
}
static void error_id(const Tok* t, const char* a, int id, const char* c) { error3(t, a, ident_str(id), c); }
static int g_quiet;                         /* the second pass over a function: no warnings again */
static void warn_at(const Tok* t, const char* msg) {
    if (g_quiet) return;
    show_location(t); ostr("warning: "); ostr(msg); ochar('\n');
    show_line(t);
}

static char* str_alloc(int n) {
    if (g_strpool_used + n > STR_POOL) { ostr("kcc: out of string memory\n"); kcc_longjmp(&g_err_jb, 1); }
    char* p = g_strpool + g_strpool_used; g_strpool_used += n; return p;
}

/* Path helpers --------------------------------------------------------- */
enum { KCC_PATH = 160 };  /* current sys_readfile/sys_writefile limit */
static const char* g_project_root;

/* The IDE supplies the validated project cwd. Includes may move to a sibling
 * (../gfx/foo.h), but cannot cross that root at any point in normalization. */
static int resolve_path(const char* base, const char* input, char out[KCC_PATH]) {
    int used = 1, floor = 1;
    if (!input || !input[0] || !base || base[0] != '/') return 0;
    out[0] = '/'; out[1] = 0;
    if (g_project_root) {
        floor = k_strlen(g_project_root);
        if (input[0] == '/' || floor < 1 || floor >= KCC_PATH ||
            k_strlen(base) < floor || !k_memeq(base, g_project_root, floor) ||
            (floor > 1 && base[floor] && base[floor] != '/')) return 0;
    }
    if (input[0] != '/') {
        used = k_strlen(base);
        if (used >= KCC_PATH) return 0;
        k_memcpy(out, base, used + 1);
    }
    for (const char* p = input; *p;) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char* part = p;
        while (*p && *p != '/') ++p;
        int n = (int)(p - part);
        if (n == 1 && part[0] == '.') continue;
        if (n == 2 && part[0] == '.' && part[1] == '.') {
            if (used == floor) { if (g_project_root) return 0; continue; }
            while (used > floor && out[used - 1] != '/') --used;
            if (used > floor) --used;
            continue;
        }
        int slash = used > 1;
        if (used + slash + n >= KCC_PATH) return 0;
        if (slash) out[used++] = '/';
        k_memcpy(out + used, part, n); used += n;
    }
    out[used] = 0;
    return used > 1;
}
#ifdef KOS_KCC_USER_COMPILER
/* Files carried inside kcc-user (kcc_urt_files.S), under the made-up
   directory /.kcc: system headers are /.kcc/include/<name>. */
#define KCC_SYSFILE(sym) extern const char sym##_start[], sym##_end[];
KCC_SYSFILE(kcc_urt_c) KCC_SYSFILE(kcc_inc_user_syscall_h) KCC_SYSFILE(kcc_inc_gfx_h)
KCC_SYSFILE(kcc_inc_e1000_stats_h) KCC_SYSFILE(kcc_inc_cpu_sample_h) KCC_SYSFILE(kcc_inc_hw_inventory_h)
KCC_SYSFILE(kcc_inc_audio_h) KCC_SYSFILE(kcc_inc_gfx3d_h) KCC_SYSFILE(kcc_g3d_internal_h)
KCC_SYSFILE(kcc_g3d_device_h) KCC_SYSFILE(kcc_g3d_math_c) KCC_SYSFILE(kcc_g3d_context_c)
KCC_SYSFILE(kcc_g3d_draw_c) KCC_SYSFILE(kcc_g3d_raster_c) KCC_SYSFILE(kcc_g3d_backend_c)
KCC_SYSFILE(kcc_g3d_user_h) KCC_SYSFILE(kcc_g3d_user_c)
static const struct { const char* name; const char* start; const char* end; } g_sysfiles[] = {
    {"/.kcc/runtime.c", kcc_urt_c_start, kcc_urt_c_end},
    {"/.kcc/include/kos/user_syscall.h", kcc_inc_user_syscall_h_start, kcc_inc_user_syscall_h_end},
    {"/.kcc/include/kos/e1000_stats.h", kcc_inc_e1000_stats_h_start, kcc_inc_e1000_stats_h_end},
    {"/.kcc/include/kos/cpu_sample.h", kcc_inc_cpu_sample_h_start, kcc_inc_cpu_sample_h_end},
    {"/.kcc/include/kos/hw_inventory.h", kcc_inc_hw_inventory_h_start, kcc_inc_hw_inventory_h_end},
    {"/.kcc/include/kos/gfx.h", kcc_inc_gfx_h_start, kcc_inc_gfx_h_end},
    {"/.kcc/include/kos/audio.h", kcc_inc_audio_h_start, kcc_inc_audio_h_end},
    {"/.kcc/include/kos/gfx3d.h", kcc_inc_gfx3d_h_start, kcc_inc_gfx3d_h_end},
    {"/.kcc/libgfx3d/g3d_internal.h", kcc_g3d_internal_h_start, kcc_g3d_internal_h_end},
    {"/.kcc/libgfx3d/g3d_device.h", kcc_g3d_device_h_start, kcc_g3d_device_h_end},
    {"/.kcc/libgfx3d/math.c", kcc_g3d_math_c_start, kcc_g3d_math_c_end},
    {"/.kcc/libgfx3d/context.c", kcc_g3d_context_c_start, kcc_g3d_context_c_end},
    {"/.kcc/libgfx3d/draw.c", kcc_g3d_draw_c_start, kcc_g3d_draw_c_end},
    {"/.kcc/libgfx3d/raster.c", kcc_g3d_raster_c_start, kcc_g3d_raster_c_end},
    {"/.kcc/libgfx3d/backend.c", kcc_g3d_backend_c_start, kcc_g3d_backend_c_end},
    {"/.kcc/libgfx3d/g3d_user.h", kcc_g3d_user_h_start, kcc_g3d_user_h_end},
    {"/.kcc/libgfx3d/user_device.c", kcc_g3d_user_c_start, kcc_g3d_user_c_end},
    {0, 0, 0}
};
static int g_uses_gfx3d;                   /* <kos/gfx3d.h> seen: link libgfx3d */
#endif

static int load_file(const char* path, const Tok* where) {
    if (k_strlen(path) >= (int)sizeof(g_files[0].name)) error_at(where, "source path too long");
    /* a header included again: the text read the first time */
    for (int i = 0; i < g_nfiles; ++i) if (k_streq(path, g_files[i].name)) return i;
    if (g_nfiles >= MAX_FILES) error_at(where, "too many source files");
#ifdef KOS_KCC_USER_COMPILER
    if (k_strlen(path) > 6 && k_memeq(path, "/.kcc/", 6)) {
        for (int i = 0; g_sysfiles[i].name; ++i) {
            if (!k_streq(path, g_sysfiles[i].name)) continue;
            SrcFile* f = &g_files[g_nfiles];
            int pl = k_strlen(path);
            k_memcpy(f->name, path, pl); f->name[pl] = 0;
            f->buf = g_sysfiles[i].start; f->len = (int)(g_sysfiles[i].end - g_sysfiles[i].start);
            if (k_streq(path, "/.kcc/include/kos/gfx3d.h")) g_uses_gfx3d = 1;
            return g_nfiles++;
        }
        return -1;
    }
#endif
    int room = FILE_POOL - g_filepool_used - 1;
    if (room <= 0) error_at(where, "sources too large");
    char* buf = g_filepool + g_filepool_used;
    int n = kos_readfile((const int8_t*)path, (uint8_t*)buf, (uint32_t)room);
    if (n < 0) return -1;
    buf[n] = 0;
    g_filepool_used += n + 1;
    SrcFile* f = &g_files[g_nfiles];
    int pl = k_strlen(path);
    k_memcpy(f->name, path, pl); f->name[pl] = 0;
    f->buf = buf; f->len = n;
    return g_nfiles++;
}

/* ------------------------------------------------------------------ */
/* Lexer                                                               */
/* ------------------------------------------------------------------ */
typedef struct { const char* p; const char* end; int file; int line; int bol; } Src;
static Src g_src[16];
static int g_nsrc;

static Tok g_errtok;                       /* location for lexer errors */
static void lex_error(Src* S, const char* msg) {
    g_errtok.file = S->file; g_errtok.line = S->line; g_errtok.pos = S->p;
    error_at(&g_errtok, msg);
}

static int is_idstart(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_idchar(int c) { return is_idstart(c) || is_digit(c); }
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Skips blanks and comments; stops at a newline when inline. Returns 1 at
   end of line (or file) in inline mode. */
static int skip_blanks(Src* S, int inl, int* sawspace) {
    for (;;) {
        if (S->p >= S->end) return 1;
        char c = *S->p;
        if (c == '\n') {
            if (inl) return 1;
            ++S->p; ++S->line; S->bol = 1; *sawspace = 1; continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') { ++S->p; *sawspace = 1; continue; }
        if (c == '\\' && S->p + 1 < S->end && (S->p[1] == '\n' || (S->p[1] == '\r' && S->p + 2 < S->end && S->p[2] == '\n'))) {
            S->p += (S->p[1] == '\n') ? 2 : 3; ++S->line; *sawspace = 1; continue;
        }
        if (c == '/' && S->p + 1 < S->end && S->p[1] == '/') {
            while (S->p < S->end && *S->p != '\n') ++S->p;
            *sawspace = 1; continue;
        }
        if (c == '/' && S->p + 1 < S->end && S->p[1] == '*') {
            S->p += 2;
            while (S->p < S->end && !(S->p[0] == '*' && S->p + 1 < S->end && S->p[1] == '/')) {
                if (*S->p == '\n') ++S->line;
                ++S->p;
            }
            if (S->p >= S->end) lex_error(S, "unterminated comment");
            S->p += 2; *sawspace = 1; continue;
        }
        return 0;
    }
}

static int read_escape(Src* S) {
    char c = *S->p++;
    switch (c) {
        case 'n': return '\n'; case 't': return '\t'; case 'r': return '\r'; case '0':
        case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            int v = c - '0';
            for (int i = 0; i < 2 && *S->p >= '0' && *S->p <= '7'; ++i) v = v * 8 + (*S->p++ - '0');
            return v;
        }
        case 'a': return 7; case 'b': return 8; case 'f': return 12; case 'v': return 11;
        case 'e': return 27;
        case 'x': {
            int v = 0, d;
            if (hexval(*S->p) < 0) lex_error(S, "invalid \\x escape");
            while ((d = hexval(*S->p)) >= 0) { v = v * 16 + d; ++S->p; }
            return v;
        }
        default: return (u8)c;
    }
}

/* A decimal floating constant starting at `p`: digits, an optional fraction,
 * an optional exponent and an f/F (float) or l/L (long double, which is
 * double here) suffix. Up to 18 significant digits are kept exactly; the
 * scaling by the power of ten is done in the x87's 80-bit precision, so the
 * result is the nearest double or within one unit of it. */
static const char* lex_float(Src* S, const char* p, Tok* t) {
    long long m = 0;
    int exp10 = 0, kept = 0;
    for (; is_digit(*p); ++p) {
        if (kept < 18) { m = m * 10 + (*p - '0'); if (m) ++kept; }
        else ++exp10;
    }
    if (*p == '.') {
        for (++p; is_digit(*p); ++p)
            if (kept < 18) { m = m * 10 + (*p - '0'); if (m) ++kept; --exp10; }
    }
    if (*p == 'e' || *p == 'E') {
        ++p;
        int neg = 0, e = 0;
        if (*p == '+' || *p == '-') neg = *p++ == '-';
        if (!is_digit(*p)) { S->p = p; lex_error(S, "exponent has no digits"); }
        for (; is_digit(*p); ++p) if (e < 100000) e = e * 10 + (*p - '0');
        exp10 += neg ? -e : e;
    }
    long double v = (long double)m;
    if (m && exp10) {
        long double scale = 1.0L, ten = 10.0L;
        int e = exp10 < 0 ? -exp10 : exp10;
        if (e > 5000) e = 5000;
        for (; e; e >>= 1, ten *= ten) if (e & 1) scale *= ten;
        v = exp10 < 0 ? v / scale : v * scale;
    }
    t->kind = T_NUM; t->fp = 2;
    if (*p == 'f' || *p == 'F') { t->fp = 1; ++p; }
    else if (*p == 'l' || *p == 'L') ++p;
    if (is_idchar(*p)) { S->p = p; lex_error(S, "invalid suffix on a floating constant"); }
    t->fv = t->fp == 1 ? (double)(float)v : (double)v;
    return p;
}

static void lex_token(Src* S, Tok* t, int inl) {
    int space = 0;
    k_memset(t, 0, sizeof(*t));
    t->file = S->file;
    if (skip_blanks(S, inl, &space)) { t->kind = T_EOF; t->line = S->line; t->pos = S->p; return; }
    t->bol = (u8)S->bol; S->bol = 0;
    t->space = (u8)space;
    t->line = S->line;
    t->pos = S->p;
    const char* p = S->p;
    char c = *p;
    if (is_digit(c) || (c == '.' && p + 1 < S->end && is_digit(p[1]))) {
        unsigned long long v = 0; int base = 10, over = 0;
        const char* digits = p;
        if (c == '0' && (p[1] == 'x' || p[1] == 'X')) {
            base = 16; p += 2;
            if (hexval(*p) < 0) lex_error(S, "invalid hex number");
            while (hexval(*p) >= 0) { if (v >> 60) over = 1; v = v * 16 + (u32)hexval(*p++); }
        } else {
            while (is_digit(*p)) ++p;
            if (*p != '.' && *p != 'e' && *p != 'E') {
                if (c == '0') base = 8;
                for (const char* q = digits; q < p; ++q) {
                    if (base == 8 && *q > '7') { S->p = q; lex_error(S, "invalid digit in octal number"); }
                    unsigned long long n = v * (u32)base + (u32)(*q - '0');
                    if (v > 0x1999999999999999ull || n < v) over = 1;
                    v = n;
                }
            }
        }
        if (base != 16 && (*p == '.' || *p == 'e' || *p == 'E')) {
            p = lex_float(S, digits, t);
            S->p = p;
            t->slen = (int)(S->p - t->pos);
            return;
        }
        int uns = 0, nl = 0;
        for (;;) {
            if (*p == 'u' || *p == 'U') { uns = 1; ++p; }
            else if (*p == 'l' || *p == 'L') { ++nl; ++p; }
            else break;
        }
        if (nl > 2) { S->p = p; lex_error(S, "invalid number suffix"); }
        if (is_idchar(*p)) { S->p = p; lex_error(S, "invalid number suffix"); }
        if (over) { S->p = p; lex_error(S, "integer constant is too large"); }
        /* the type: int, unsigned (not for decimal), long long, unsigned long long */
        int ll = nl == 2;
        if (!uns && !ll && v > 0x7FFFFFFFull) { if (base != 10 && v <= 0xFFFFFFFFull) uns = 1; else ll = 1; }
        if (uns && !ll && v > 0xFFFFFFFFull) ll = 1;
        if (ll && !uns && v > 0x7FFFFFFFFFFFFFFFull) uns = 1;
        t->kind = T_NUM; t->val = (int)(u32)v; t->uns = (u8)uns; t->ll = (u8)ll; t->u64 = v;
        S->p = p;
    } else if (c == '\'') {
        S->p = p + 1;
        if (*S->p == '\'') lex_error(S, "empty character constant");
        int v;
        if (*S->p == '\\') { ++S->p; v = read_escape(S); }
        else v = (u8)*S->p++;
        while (S->p < S->end && *S->p != '\'' && *S->p != '\n') ++S->p;    /* 'ab': keep 'a' */
        if (*S->p != '\'') lex_error(S, "unterminated character constant");
        ++S->p;
        t->kind = T_NUM; t->val = (int)(signed char)v;
    } else if (c == '"') {
        S->p = p + 1;
        const char* q = S->p;
        int n = 0;
        while (q < S->end && *q != '"' && *q != '\n') { if (*q == '\\') ++q; ++q; ++n; }
        char* out = str_alloc(n + 1);
        int o = 0;
        while (S->p < S->end && *S->p != '"') {
            if (*S->p == '\n') lex_error(S, "unterminated string");
            if (*S->p == '\\') { ++S->p; out[o++] = (char)read_escape(S); }
            else out[o++] = *S->p++;
        }
        if (S->p >= S->end) lex_error(S, "unterminated string");
        ++S->p;
        out[o] = 0;
        t->kind = T_STR; t->str = out; t->len = o;
    } else if (is_idstart(c)) {
        while (p < S->end && is_idchar(*p)) ++p;
        t->kind = T_ID; t->id = intern(S->p, (int)(p - S->p));
        S->p = p;
    } else {
        int found = 0;
        for (int i = 0; g_puncts[i].s; ++i) {
            int l = k_strlen(g_puncts[i].s);
            if (S->p + l <= S->end && k_memeq(S->p, g_puncts[i].s, l)) {
                t->kind = T_P; t->id = g_puncts[i].id; S->p += l; found = 1; break;
            }
        }
        if (!found) {
            const char* singles = "+-*/%&|^~!<>=?:;,.(){}[]#";
            for (const char* q = singles; *q; ++q) if (*q == c) { found = 1; break; }
            if (!found) lex_error(S, "stray character in program");
            t->kind = T_P; t->id = (u8)c; ++S->p;
        }
    }
    t->slen = (int)(S->p - t->pos);
}

/* ------------------------------------------------------------------ */
/* Preprocessor                                                        */
/* ------------------------------------------------------------------ */
typedef struct {
    int name;
    int funclike;
    int nparams;
    int params[32];
    int variadic;
    int body, nbody;
} Macro;
static Macro g_macros[MAX_MACROS];
static int g_nmacros;
static Tok g_mtoks[MAX_MTOKS];
static int g_nmtoks;

static Tok g_pb[MAX_PB];                   /* pushed-back tokens (stack) */
static int g_npb;
typedef struct { int macro; int next; } HS;
static HS g_hs[MAX_HS];
static int g_nhs = 1;

static int g_id_defined, g_id_va_args, g_id_file, g_id_line;

typedef struct { int taken; } Cond;
static Cond g_conds[64];
static int g_nconds;

static int hs_has(int h, int m) { for (; h; h = g_hs[h].next) if (g_hs[h].macro == m) return 1; return 0; }
static int hs_add(int h, int m) {
    if (g_nhs >= MAX_HS) { ostr("kcc: macro expansion too deep\n"); kcc_longjmp(&g_err_jb, 1); }
    g_hs[g_nhs].macro = m; g_hs[g_nhs].next = h; return g_nhs++;
}

static void push_tok(const Tok* t) {
    if (g_npb >= MAX_PB) error_at(t, "macro expansion too large");
    g_pb[g_npb++] = *t;
}

static void skip_line(Src* S) {
    while (S->p < S->end && *S->p != '\n') {
        if (*S->p == '\\' && S->p + 1 < S->end && S->p[1] == '\n') { S->p += 2; ++S->line; continue; }
        ++S->p;
    }
}

static int define_macro(int name, int funclike) {
    int m;
    if (g_idents[name].macro) m = g_idents[name].macro - 1;
    else {
        if (g_nmacros >= MAX_MACROS) { ostr("kcc: too many macros\n"); kcc_longjmp(&g_err_jb, 1); }
        m = g_nmacros++;
        g_idents[name].macro = m + 1;
    }
    k_memset(&g_macros[m], 0, sizeof(Macro));
    g_macros[m].name = name;
    g_macros[m].funclike = funclike;
    g_macros[m].body = g_nmtoks;
    return m;
}

static void define_simple(const char* name, const char* value) {
    int id = intern_c(name);
    int m = define_macro(id, 0);
    if (value && *value) {
        Src S; S.p = value; S.end = value + k_strlen(value); S.file = -1; S.line = 0; S.bol = 0;
        for (;;) {
            Tok t; lex_token(&S, &t, 1);
            if (t.kind == T_EOF) break;
            t.file = -1;
            g_mtoks[g_nmtoks++] = t;
            g_macros[m].nbody++;
        }
    }
}

static void do_define(Src* S) {
    Tok t; lex_token(S, &t, 1);
    if (t.kind != T_ID) lex_error(S, "macro name expected");
    int funclike = (S->p < S->end && *S->p == '(');
    int m = define_macro(t.id, funclike);
    Macro* M = &g_macros[m];
    if (funclike) {
        ++S->p;
        for (;;) {
            Tok a; lex_token(S, &a, 1);
            if (a.kind == T_P && a.id == ')') break;
            if (M->nparams > 0) {
                if (!(a.kind == T_P && a.id == ',')) lex_error(S, "',' expected in macro parameters");
                lex_token(S, &a, 1);
            }
            if (a.kind == T_P && a.id == P_ELLIPSIS) {
                M->variadic = 1; M->params[M->nparams++] = g_id_va_args;
                lex_token(S, &a, 1);
                if (!(a.kind == T_P && a.id == ')')) lex_error(S, "')' expected after '...'");
                break;
            }
            if (a.kind != T_ID || M->nparams >= 32) lex_error(S, "bad macro parameter");
            M->params[M->nparams++] = a.id;
        }
    }
    M->body = g_nmtoks;
    for (;;) {
        Tok b; lex_token(S, &b, 1);
        if (b.kind == T_EOF) break;
        if (g_nmtoks >= MAX_MTOKS) lex_error(S, "too many macro tokens");
        g_mtoks[g_nmtoks++] = b;
        M->nbody++;
    }
}

/* #if expressions ------------------------------------------------------ */
static Tok g_ifl[512];
static int g_nifl, g_ifp;
static int ifx_cond(void);
static int ifx_primary(void) {
    if (g_ifp >= g_nifl) return 0;
    Tok* t = &g_ifl[g_ifp++];
    if (t->kind == T_P && t->id == '(') { int v = ifx_cond(); if (g_ifp < g_nifl) ++g_ifp; return v; }
    if (t->kind == T_P && t->id == '!') return !ifx_primary();
    if (t->kind == T_P && t->id == '-') return -ifx_primary();
    if (t->kind == T_P && t->id == '+') return ifx_primary();
    if (t->kind == T_P && t->id == '~') return ~ifx_primary();
    if (t->kind == T_NUM) return t->fp ? (int)t->fv : t->val;
    return 0;                              /* unknown identifiers are 0 */
}
static int ifx_bin(int prec) {
    int v = ifx_primary();
    for (;;) {
        if (g_ifp >= g_nifl) return v;
        Tok* t = &g_ifl[g_ifp];
        if (t->kind != T_P) return v;
        int op = t->id, p;
        switch (op) {
            case '*': case '/': case '%': p = 10; break;
            case '+': case '-': p = 9; break;
            case P_SHL: case P_SHR: p = 8; break;
            case '<': case '>': case P_LE: case P_GE: p = 7; break;
            case P_EQ: case P_NE: p = 6; break;
            case '&': p = 5; break;
            case '^': p = 4; break;
            case '|': p = 3; break;
            case P_LAND: p = 2; break;
            case P_LOR: p = 1; break;
            default: return v;
        }
        if (p < prec) return v;
        ++g_ifp;
        int r = ifx_bin(p + 1);
        switch (op) {
            case '*': v = v * r; break;
            case '/': v = r ? v / r : 0; break;
            case '%': v = r ? v % r : 0; break;
            case '+': v = v + r; break;
            case '-': v = v - r; break;
            case P_SHL: v = v << r; break;
            case P_SHR: v = v >> r; break;
            case '<': v = v < r; break;
            case '>': v = v > r; break;
            case P_LE: v = v <= r; break;
            case P_GE: v = v >= r; break;
            case P_EQ: v = v == r; break;
            case P_NE: v = v != r; break;
            case '&': v = v & r; break;
            case '^': v = v ^ r; break;
            case '|': v = v | r; break;
            case P_LAND: v = v && r; break;
            case P_LOR: v = v || r; break;
        }
    }
}
static int ifx_cond(void) {
    int c = ifx_bin(1);
    if (g_ifp < g_nifl && g_ifl[g_ifp].kind == T_P && g_ifl[g_ifp].id == '?') {
        ++g_ifp;
        int a = ifx_cond();
        if (g_ifp < g_nifl) ++g_ifp;       /* ':' */
        int b = ifx_cond();
        return c ? a : b;
    }
    return c;
}
static void ifl_add(Src* S, const Tok* t) {
    if (g_nifl >= 512) lex_error(S, "#if line too long");
    g_ifl[g_nifl++] = *t;
}
static void ifl_expand(Src* S, const Tok* t, int depth) {
    if (t->kind == T_ID && g_idents[t->id].macro && depth < 8) {
        Macro* M = &g_macros[g_idents[t->id].macro - 1];
        if (!M->funclike) {
            for (int i = 0; i < M->nbody; ++i) ifl_expand(S, &g_mtoks[M->body + i], depth + 1);
            return;
        }
    }
    ifl_add(S, t);
}
static int eval_if_line(Src* S) {
    g_nifl = 0;
    for (;;) {
        Tok t; lex_token(S, &t, 1);
        if (t.kind == T_EOF) break;
        if (t.kind == T_ID && t.id == g_id_defined) {
            Tok n; lex_token(S, &n, 1);
            int paren = (n.kind == T_P && n.id == '(');
            if (paren) lex_token(S, &n, 1);
            if (n.kind != T_ID) lex_error(S, "identifier expected after 'defined'");
            if (paren) { Tok c; lex_token(S, &c, 1); }
            Tok v; k_memset(&v, 0, sizeof(v)); v.kind = T_NUM; v.val = g_idents[n.id].macro ? 1 : 0;
            ifl_add(S, &v);
            continue;
        }
        ifl_expand(S, &t, 0);
    }
    g_ifp = 0;
    return ifx_cond();
}

/* Skips a false group; returns 1 at #else, 2 at #elif (rest of the line
   unread), 3 at #endif. */
static int skip_group(Src* S) {
    int depth = 0;
    for (;;) {
        /* at the start of a line */
        const char* p = S->p;
        while (p < S->end && (*p == ' ' || *p == '\t' || *p == '\r')) ++p;
        if (p < S->end && *p == '#') {
            ++p;
            while (p < S->end && (*p == ' ' || *p == '\t')) ++p;
            const char* w = p;
            while (p < S->end && is_idchar(*p)) ++p;
            int n = (int)(p - w);
            if ((n == 2 && k_memeq(w, "if", 2)) || (n == 5 && k_memeq(w, "ifdef", 5)) || (n == 6 && k_memeq(w, "ifndef", 6))) ++depth;
            else if (n == 5 && k_memeq(w, "endif", 5)) {
                if (depth == 0) { S->p = p; skip_line(S); return 3; }
                --depth;
            } else if (depth == 0 && n == 4 && k_memeq(w, "else", 4)) { S->p = p; skip_line(S); return 1; }
            else if (depth == 0 && n == 4 && k_memeq(w, "elif", 4)) { S->p = p; return 2; }
        }
        S->p = p;
        skip_line(S);
        if (S->p >= S->end) lex_error(S, "#if without #endif");
        ++S->p; ++S->line;              /* the newline */
    }
}

static void start_if(Src* S, int value) {
    if (g_nconds >= 64) lex_error(S, "#if nesting too deep");
    g_conds[g_nconds++].taken = value;
    while (!value) {
        int r = skip_group(S);
        if (r == 3) { --g_nconds; return; }
        if (r == 1) { g_conds[g_nconds - 1].taken = 1; return; }
        value = eval_if_line(S);
        if (value) g_conds[g_nconds - 1].taken = 1;
    }
}

static const char* g_std_headers[] = {
    "stdio.h", "stdlib.h", "string.h", "strings.h", "ctype.h", "stdarg.h", "stdbool.h", "stddef.h",
    "stdint.h", "limits.h", "time.h", "assert.h", "conio.h", "unistd.h", "kos.h", "errno.h",
    "inttypes.h", "memory.h", "malloc.h", "iso646.h", "kos/gfx.h", "kos/gfx3d.h", "math.h", "float.h",
    "stdnoreturn.h", "stdalign.h", "sched.h", 0
};

static void do_include(Src* S) {
    const int include_line = S->line;
    int sp = 0;
    skip_blanks(S, 1, &sp);
    if (S->p >= S->end || (*S->p != '"' && *S->p != '<')) lex_error(S, "#include expects \"file\" or <file>");
    char close = (*S->p == '"') ? '"' : '>';
    int sys = (close == '>');
    ++S->p;
    const char* n0 = S->p;
    while (S->p < S->end && *S->p != close && *S->p != '\n') ++S->p;
    if (S->p >= S->end || *S->p != close) lex_error(S, "unterminated #include file name");
    int nlen = (int)(S->p - n0);
    ++S->p;
    skip_line(S);
    char name[KCC_PATH];
    if (!nlen || nlen >= KCC_PATH) lex_error(S, "invalid or too long #include file name");
    for (int i = 0; i < nlen; ++i)
        if ((u8)n0[i] < 32 || (u8)n0[i] == 127) lex_error(S, "invalid #include file name");
    k_memcpy(name, n0, nlen); name[nlen] = 0;
    int stdh = 0;
    for (int i = 0; g_std_headers[i]; ++i) if (k_streq(name, g_std_headers[i])) stdh = 1;
    if (sys) {
#ifdef KOS_KCC_USER_COMPILER
        /* <kos/...> headers are the real ones, carried by kcc-user */
        if (nlen > 4 && k_memeq(name, "kos/", 4)) {
            char path[KCC_PATH];
            if (nlen + 15 >= KCC_PATH) lex_error(S, "invalid or too long #include file name");
            k_memcpy(path, "/.kcc/include/", 14); k_memcpy(path + 14, name, nlen + 1);
            g_errtok.file = S->file; g_errtok.line = include_line; g_errtok.pos = n0;
            int f = load_file(path, &g_errtok);
            if (f < 0) error3(&g_errtok, "no system header <", name, "> in Ring 3 (see kernel/docs/kcc.md)");
            if (g_nsrc >= 16) lex_error(S, "#include nested too deeply");
            Src* N = &g_src[g_nsrc++];
            N->p = g_files[f].buf; N->end = g_files[f].buf + g_files[f].len; N->file = f; N->line = 1; N->bol = 1;
            return;
        }
        /* the C library comes with the runtime; the kernel's libc headers too */
        if (nlen > 9 && k_memeq(name, "lib/libc/", 9)) return;
#endif
        if (!stdh) { g_errtok.file = S->file; g_errtok.line = include_line; g_errtok.pos = n0; warn_at(&g_errtok, "unknown system header ignored (the runtime provides the C library)"); }
        return;
    }
    char path[KCC_PATH], dir[KCC_PATH];
    const char* enclosing = S->file >= 0 ? g_files[S->file].name : "";
    const char* cwd = (const char*)kos_cwd();
    int slash = 0;
    for (int i = 0; enclosing[i]; ++i) if (enclosing[i] == '/') slash = i;
    const char* base = cwd && cwd[0] == '/' ? cwd : "/";
    if (enclosing[0] == '/') {
        int n = slash ? slash : 1;
        k_memcpy(dir, enclosing, n); dir[n] = 0;
        base = dir;
    }
    g_errtok.file = S->file; g_errtok.line = include_line; g_errtok.pos = n0;
    /* the files kcc carries include each other: no project bounds there */
    const char* root = g_project_root;
    if (k_strlen(enclosing) > 6 && k_memeq(enclosing, "/.kcc/", 6)) g_project_root = 0;
    const int resolved = resolve_path(base, name, path);
    g_project_root = root;
    if (!resolved)
        error_at(&g_errtok, "include path too long or outside project");
    int f = load_file(path, &g_errtok);
    if (f < 0) {
        if (stdh) return;                  /* "stdio.h": the runtime has it */
        error3(&g_errtok, "cannot open include file '", path, "'");
    }
    if (g_nsrc >= 16) lex_error(S, "#include nested too deeply");
    Src* N = &g_src[g_nsrc++];
    N->p = g_files[f].buf; N->end = g_files[f].buf + g_files[f].len; N->file = f; N->line = 1; N->bol = 1;
}

static void directive(Src* S) {
    int sp = 0;
    if (skip_blanks(S, 1, &sp)) return;           /* lone '#' */
    Tok t; lex_token(S, &t, 1);
    if (t.kind == T_NUM) { skip_line(S); return; } /* # 12 "file" line markers */
    if (t.kind != T_ID) lex_error(S, "invalid preprocessor directive");
    const char* w = g_idents[t.id].s; int n = g_idents[t.id].len;
#define IS(s) (n == (int)sizeof(s) - 1 && k_memeq(w, s, n))
    if (IS("define")) do_define(S);
    else if (IS("undef")) {
        Tok a; lex_token(S, &a, 1);
        if (a.kind == T_ID) g_idents[a.id].macro = 0;
        skip_line(S);
    } else if (IS("include")) do_include(S);
    else if (IS("ifdef") || IS("ifndef")) {
        Tok a; lex_token(S, &a, 1);
        if (a.kind != T_ID) lex_error(S, "macro name expected");
        int d = g_idents[a.id].macro != 0;
        skip_line(S);
        start_if(S, IS("ifdef") ? d : !d);
    } else if (IS("if")) {
        int v = eval_if_line(S);
        start_if(S, v);
    } else if (IS("elif") || IS("else")) {
        if (!g_nconds) lex_error(S, "#else/#elif without #if");
        skip_line(S);
        for (;;) { int r = skip_group(S); if (r == 3) break; if (r == 2) skip_line(S); }
        --g_nconds;
    } else if (IS("endif")) {
        if (!g_nconds) lex_error(S, "#endif without #if");
        --g_nconds; skip_line(S);
    } else if (IS("error")) {
        int s2 = 0; skip_blanks(S, 1, &s2);
        const char* m0 = S->p; skip_line(S);
        g_errtok.file = S->file; g_errtok.line = S->line; g_errtok.pos = m0;
        char msg[120]; int ml = (int)(S->p - m0); if (ml > 118) ml = 118;
        k_memcpy(msg, m0, ml); msg[ml] = 0;
        error3(&g_errtok, "#error ", msg, 0);
    } else if (IS("pragma") || IS("line") || IS("warning") || IS("ident")) skip_line(S);
    else lex_error(S, "unknown preprocessor directive");
#undef IS
}

static Tok get_raw(void) {
    for (;;) {
        Src* S = &g_src[g_nsrc - 1];
        Tok t; lex_token(S, &t, 0);
        if (t.kind == T_EOF) {
            if (g_nsrc > 1) { --g_nsrc; continue; }
            return t;
        }
        if (t.kind == T_P && t.id == '#' && t.bol) { directive(S); continue; }
        return t;
    }
}

static Tok fetch_unexpanded(void) {
    if (g_npb) return g_pb[--g_npb];
    return get_raw();
}

/* Function-like macro arguments, collected unexpanded. */
static Tok g_args[MAX_MACRO_BUFFER];
static int g_argstart[33], g_arglen[33];

static Tok stringize(const Tok* first, int n, const Tok* at) {
    int total = 0;
    for (int i = 0; i < n; ++i) total += first[i].slen + 3;
    char* s = str_alloc(total + 1);
    int o = 0;
    for (int i = 0; i < n; ++i) {
        if (i > 0 && first[i].space) s[o++] = ' ';
        const Tok* t = &first[i];
        if (t->kind == T_STR) {
            s[o++] = '"';
            for (int k = 0; k < t->len && o < total - 2; ++k) {
                if (t->str[k] == '"' || t->str[k] == '\\') s[o++] = '\\';
                s[o++] = t->str[k];
            }
            s[o++] = '"';
        } else if (t->pos) { k_memcpy(s + o, t->pos, t->slen); o += t->slen; }
    }
    s[o] = 0;
    Tok r = *at; r.kind = T_STR; r.str = s; r.len = o;
    return r;
}

static Tok g_expbuf[MAX_MACRO_BUFFER];
static Tok next_tok(void) {
    for (;;) {
        Tok t = fetch_unexpanded();
        if (t.kind != T_ID) return t;
        if (t.id == g_id_line) { t.kind = T_NUM; t.val = t.line; return t; }
        if (t.id == g_id_file) {
            t.kind = T_STR;
            t.str = (t.file >= 0) ? g_files[t.file].name : "<builtin>";
            t.len = k_strlen(t.str);
            return t;
        }
        int mi = g_idents[t.id].macro;
        if (!mi || hs_has(t.hs, mi)) return t;
        Macro* M = &g_macros[mi - 1];
        int nhs = hs_add(t.hs, mi);
        int nout = 0;
        if (!M->funclike) {
            for (int i = 0; i < M->nbody; ++i) {
                Tok b = g_mtoks[M->body + i];
                b.hs = nhs; b.line = t.line; b.file = (b.file < 0) ? t.file : b.file;
                if (i == 0) { b.space = t.space; b.bol = t.bol; }
                if (nout >= MAX_MACRO_BUFFER) error_at(&t, "macro expansion too large");
                g_expbuf[nout++] = b;
            }
        } else {
            Tok lp = fetch_unexpanded();
            if (!(lp.kind == T_P && lp.id == '(')) { push_tok(&lp); return t; }
            int nargs = 0, depth = 0, na = 0;
            g_argstart[0] = 0;
            for (;;) {
                Tok a = fetch_unexpanded();
                if (a.kind == T_EOF) error_id(&t, "unterminated call of macro '", t.id, "'");
                if (a.kind == T_P && (a.id == '(' || a.id == '[' || a.id == '{')) ++depth;
                if (a.kind == T_P && (a.id == ']' || a.id == '}')) --depth;
                if (a.kind == T_P && a.id == ')') {
                    if (depth == 0) break;
                    --depth;
                }
                if (a.kind == T_P && a.id == ',' && depth == 0 &&
                    !(M->variadic && nargs == M->nparams - 1)) {
                    g_arglen[nargs] = na - g_argstart[nargs];
                    if (++nargs >= 32) error_at(&t, "too many macro arguments");
                    g_argstart[nargs] = na;
                    continue;
                }
                if (na >= MAX_MACRO_BUFFER) error_at(&t, "macro arguments too long");
                g_args[na++] = a;
            }
            g_arglen[nargs] = na - g_argstart[nargs];
            ++nargs;
            if (nargs == 1 && g_arglen[0] == 0 && M->nparams == 0) nargs = 0;
            if (nargs != M->nparams && !(M->variadic && nargs == M->nparams - 1))
                error_id(&t, "wrong number of arguments for macro '", t.id, "'");
            if (M->variadic && nargs == M->nparams - 1) { g_argstart[nargs] = na; g_arglen[nargs] = 0; }
            for (int i = 0; i < M->nbody; ++i) {
                Tok b = g_mtoks[M->body + i];
                int pi = -1;
                if (b.kind == T_P && b.id == '#' && i + 1 < M->nbody && g_mtoks[M->body + i + 1].kind == T_ID) {
                    int pid = g_mtoks[M->body + i + 1].id;
                    for (int k = 0; k < M->nparams; ++k) if (M->params[k] == pid) pi = k;
                    if (pi >= 0) {
                        Tok s = stringize(&g_args[g_argstart[pi]], g_arglen[pi], &t);
                        s.hs = nhs;
                        if (nout >= MAX_MACRO_BUFFER) error_at(&t, "macro expansion too large");
                        g_expbuf[nout++] = s;
                        ++i;
                        continue;
                    }
                }
                if (b.kind == T_P && b.id == P_HASHHASH) continue;   /* pasting unsupported: drop */
                if (b.kind == T_ID) for (int k = 0; k < M->nparams; ++k) if (M->params[k] == b.id) pi = k;
                if (pi >= 0) {
                    for (int k = 0; k < g_arglen[pi]; ++k) {
                        Tok a = g_args[g_argstart[pi] + k];
                        if (k == 0) a.space = b.space;
                        if (nout >= MAX_MACRO_BUFFER) error_at(&t, "macro expansion too large");
                        g_expbuf[nout++] = a;
                    }
                } else {
                    b.hs = nhs; b.line = t.line; b.file = (b.file < 0) ? t.file : b.file;
                    if (nout >= MAX_MACRO_BUFFER) error_at(&t, "macro expansion too large");
                    g_expbuf[nout++] = b;
                }
            }
            if (nout) { g_expbuf[0].bol = t.bol; }
        }
        for (int i = nout - 1; i >= 0; --i) {
            /* argument tokens keep their own hide set plus this macro */
            if (g_expbuf[i].hs != nhs) g_expbuf[i].hs = hs_add(g_expbuf[i].hs, mi);
            push_tok(&g_expbuf[i]);
        }
    }
}

static void tokenize_file(int f) {
    g_nsrc = 1;
    g_src[0].p = g_files[f].buf; g_src[0].end = g_files[f].buf + g_files[f].len;
    g_src[0].file = f; g_src[0].line = 1; g_src[0].bol = 1;
    g_nconds = 0;
    for (;;) {
        Tok t = next_tok();
        if (t.kind == T_EOF) break;
        if (g_ntoks >= MAX_TOKS - 1) error_at(&t, "program too long");
        g_toks[g_ntoks++] = t;
    }
    if (g_nconds) { g_errtok.file = f; g_errtok.line = g_src[0].line; g_errtok.pos = 0; error_at(&g_errtok, "#if without #endif"); }
}

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */
/* long double is double. long long and double are aligned to 4, as gcc does
 * on i386, so structs have the same layout. */
enum { TY_VOID, TY_CHAR, TY_SHORT, TY_INT, TY_PTR, TY_ARRAY, TY_FUNC, TY_STRUCT, TY_LLONG, TY_FLOAT, TY_DOUBLE };
typedef struct Member { struct Member* next; struct Type* ty; int name; int offset; } Member;
typedef struct Type {
    int kind, size, align, uns;
    struct Type* base;      /* pointer/array element */
    int len;                /* array length, -1 if unknown */
    Member* mem;            /* struct members */
    int is_union, complete;
    struct Type* ret;       /* function */
    struct Type* params;
    struct Type* next;      /* next parameter */
    int nparams, variadic, oldstyle;
    int name;               /* declared identifier */
    Tok* name_tok;
} Type;
static Type g_types[MAX_TYPES];
static int g_ntypes;
static Member g_members[MAX_MEMBERS];
static int g_nmembers;

static Type* new_type(int kind, int size, int align) {
    if (g_ntypes >= MAX_TYPES) { ostr("kcc: too many types\n"); kcc_longjmp(&g_err_jb, 1); }
    Type* t = &g_types[g_ntypes++];
    k_memset(t, 0, sizeof(*t));
    t->kind = kind; t->size = size; t->align = align;
    return t;
}
static Type* copy_type(Type* t) { Type* c = new_type(0, 0, 0); *c = *t; c->next = 0; return c; }
static Type *ty_void, *ty_char, *ty_uchar, *ty_short, *ty_ushort, *ty_int, *ty_uint;
static Type *ty_llong, *ty_ullong, *ty_float, *ty_double;

static Type* pointer_to(Type* base) { Type* t = new_type(TY_PTR, 4, 4); t->base = base; t->uns = 1; return t; }
static Type* array_of(Type* base, int len) {
    Type* t = new_type(TY_ARRAY, len < 0 ? 0 : base->size * len, base->align);
    t->base = base; t->len = len; return t;
}
static Type* func_type(Type* ret) { Type* t = new_type(TY_FUNC, 1, 1); t->ret = ret; return t; }
static int is_integer(Type* t) { return t->kind == TY_CHAR || t->kind == TY_SHORT || t->kind == TY_INT || t->kind == TY_LLONG; }
static int is_flt(Type* t) { return t->kind == TY_FLOAT || t->kind == TY_DOUBLE; }
static int is_arith(Type* t) { return is_integer(t) || is_flt(t); }
static int align_to(int n, int a) { return (n + a - 1) / a * a; }

/* Where a value of this type is while it is worked on: eax, edx:eax, the
 * top of the x87 stack, or eax holding its address (structs, arrays). */
enum { VC_VOID, VC_INT, VC_LL, VC_FP, VC_ADDR };
static int vclass(Type* t) {
    switch (t->kind) {
        case TY_VOID: return VC_VOID;
        case TY_LLONG: return VC_LL;
        case TY_FLOAT: case TY_DOUBLE: return VC_FP;
        case TY_STRUCT: case TY_ARRAY: case TY_FUNC: return VC_ADDR;
        default: return VC_INT;
    }
}

/* ------------------------------------------------------------------ */
/* Symbols and scopes                                                  */
/* ------------------------------------------------------------------ */
enum { S_VAR, S_FUNC, S_TYPEDEF, S_ENUM, S_TAG };
enum { SEC_NONE, SEC_CODE, SEC_DATA, SEC_BSS };
typedef struct Sym {
    int kind, name;
    Type* ty;
    int local;              /* local variable: offset from ebp */
    int offset;             /* local: ebp offset; global: section offset; function: code offset */
    int sec;
    int defined;
    int val;                /* enum constant */
    int prelude;            /* defined in the runtime (a user definition replaces it) */
    int weak;               /* __attribute__((weak)): another definition replaces it */
    int is_tag;
    int is_static;          /* file scope 'static': private to its source file */
    int unit;               /* source file (0: the runtime) of a file scope symbol */
    int seq;                /* local: its number in the function (register allocation) */
    int reg;                /* local kept in a register: its number (3 ebx, 6 esi, 7 edi), else 0 */
    int inl;                /* function: the token after its '{' when calls to it are inlined */
    void* alias;            /* an inlined function's parameter: the argument (a Node) it stands for */
    int calls;              /* -P: the data offset of the function's call counter, else -1 */
    struct Sym* shadow;
    Tok* tok;
} Sym;
static Sym g_syms[MAX_SYMS];
static int g_nsyms;
static Sym* g_scope[MAX_SCOPE];
static int g_nscope;
static int g_scope_marks[256];
static int g_depth;
static Sym* g_globals[MAX_SYMS];           /* every global, for linking */
static int g_nglobals;
static int g_in_prelude;
/* Every source file given to kcc is compiled in turn with the macros, types
   and declarations of the ones before (as if #included one after another),
   but 'static' names stay private to their file: a file may define a static
   with the name of another file's static. g_unit_start[i] is the first token
   of source file i + 1 (file 0 is the runtime). */
static int g_unit_start[40];
static int g_nunits;
static int g_unit;
static int g_decl_static;
/* An earlier declaration that another file's declaration does not refer to */
static int private_to_other_unit(Sym* s, int is_static) {
    return s && s->unit != g_unit && (s->is_static || is_static);
}

static Sym* new_sym(int kind, int name, Type* ty) {
    if (g_nsyms >= MAX_SYMS) { ostr("kcc: too many symbols\n"); kcc_longjmp(&g_err_jb, 1); }
    Sym* s = &g_syms[g_nsyms++];
    k_memset(s, 0, sizeof(*s));
    s->kind = kind; s->name = name; s->ty = ty;
    return s;
}
static void scope_push_sym(Sym* s) {
    if (g_nscope >= MAX_SCOPE) { ostr("kcc: scope too large\n"); kcc_longjmp(&g_err_jb, 1); }
    g_scope[g_nscope++] = s;
    if (s->is_tag) { s->shadow = g_idents[s->name].tag; g_idents[s->name].tag = s; }
    else { s->shadow = g_idents[s->name].sym; g_idents[s->name].sym = s; }
}
static void enter_scope(void) { g_scope_marks[g_depth++] = g_nscope; }
static void leave_scope(void) {
    int mark = g_scope_marks[--g_depth];
    while (g_nscope > mark) {
        Sym* s = g_scope[--g_nscope];
        if (s->is_tag) g_idents[s->name].tag = s->shadow;
        else g_idents[s->name].sym = s->shadow;
    }
}
static Sym* find_sym(int name) { return g_idents[name].sym; }
/* Was the symbol declared in the current scope? */
static int in_current_scope(Sym* s) {
    for (int i = g_depth > 0 ? g_scope_marks[g_depth - 1] : 0; i < g_nscope; ++i)
        if (g_scope[i] == s) return 1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Code and data buffers, fixups                                       */
/* ------------------------------------------------------------------ */
/* The code is generated in place in the output file: g_out holds the ELF
   header, the code at CODE_OFF, then (at link time) the data. */
static u8 g_out[CODE_OFF + MAX_CODE + 4096 + MAX_DATA];
#define g_code (g_out + CODE_OFF)
static int g_clen;
static u8 g_data[MAX_DATA];
static int g_dlen;
static int g_bsslen;
enum { F_REL, F_ABS };
typedef struct { u8 sec, kind; int pos; Sym* sym; int tsec; int toff; } Fix;
static Fix g_fix[MAX_FIX];
static int g_nfix;
static Tok* g_cur_tok;                      /* for "program too large" */

static void e1(int b) {
    if (g_clen >= MAX_CODE) error_at(g_cur_tok, "program too large");
    g_code[g_clen++] = (u8)b;
}
static void e2(int a, int b) { e1(a); e1(b); }
static void e3(int a, int b, int c) { e1(a); e1(b); e1(c); }
static void e4(u32 v) { e1(v & 0xFF); e1((v >> 8) & 0xFF); e1((v >> 16) & 0xFF); e1(v >> 24); }
static void put32(u8* p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }
static u32 get32(const u8* p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }

static void add_fix(int sec, int kind, int pos, Sym* sym, int tsec, int toff) {
    if (g_nfix >= MAX_FIX) error_at(g_cur_tok, "program too large (relocations)");
    Fix* f = &g_fix[g_nfix++];
    f->sec = (u8)sec; f->kind = (u8)kind; f->pos = pos; f->sym = sym; f->tsec = tsec; f->toff = toff;
}
/* 32-bit absolute address of a symbol / data offset, emitted in code. */
static void e_abs(Sym* sym, int tsec, int toff) { add_fix(SEC_CODE, F_ABS, g_clen, sym, tsec, toff); e4(0); }

static int data_alloc(int size, int align) {
    if (align < 1) align = 1;
    g_dlen = align_to(g_dlen, align);
    if (g_dlen + size > MAX_DATA) error_at(g_cur_tok, "too much initialized data");
    int off = g_dlen; g_dlen += size;
    return off;
}

/* Jumps -------------------------------------------------------------- */
static int jmp_fwd(void) { e1(0xE9); int p = g_clen; e4(0); return p; }
/* Code positions jumps may land on: the shortcuts never reuse a register's
   value across one (see load_am) */
static int g_barrier = -1;
static int here(void) { g_barrier = g_clen; return g_clen; }
static void patch(int at, int target) {
    if (target == g_clen) g_barrier = g_clen;
    put32(g_code + at, (u32)(target - (at + 4)));
}
static void jmp_to(int target) { e1(0xE9); e4((u32)(target - (g_clen + 4))); }

/* ------------------------------------------------------------------ */
/* Expression trees                                                    */
/* ------------------------------------------------------------------ */
enum {
    N_NUM, N_STR, N_VAR, N_MEMBER, N_DEREF, N_ADDR, N_CALL, N_ASSIGN, N_OPASSIGN, N_INC,
    N_ADD, N_SUB, N_MUL, N_DIV, N_MOD, N_AND, N_OR, N_XOR, N_SHL, N_SHR,
    N_EQ, N_NE, N_LT, N_LE, N_LOGAND, N_LOGOR, N_NOT, N_BNOT, N_NEG,
    N_COND, N_COMMA, N_CAST, N_EXIT, N_BUILTIN
};
typedef struct Node {
    int kind;
    Type* ty;
    struct Node *a, *b, *c, *next;
    Sym* var;
    int val;                /* number, op, delta */
    int off;                /* member offset, string data offset, post flag */
    int uns;                /* unsigned operation */
    Tok* tok;
    long long llv;          /* long long constant */
    double fv;              /* floating constant */
} Node;
static Node g_nodes[MAX_NODES];
static int g_nnodes;

static Node* new_node(int kind, Tok* t) {
    if (g_nnodes >= MAX_NODES) error_at(t, "function too large (expression nodes)");
    Node* n = &g_nodes[g_nnodes++];
    k_memset(n, 0, sizeof(*n));
    n->kind = kind; n->tok = t;
    return n;
}
static Node* new_num(int v, Tok* t) { Node* n = new_node(N_NUM, t); n->val = v; n->llv = v; n->fv = v; n->ty = ty_int; return n; }
static Node* new_llnum(long long v, Type* ty, Tok* t) {
    Node* n = new_node(N_NUM, t); n->llv = v; n->val = (int)v; n->ty = ty; return n;
}
static Node* new_fnum(double v, Type* ty, Tok* t) {
    Node* n = new_node(N_NUM, t); n->fv = ty->kind == TY_FLOAT ? (double)(float)v : v; n->ty = ty; return n;
}

/* Integer promotion / usual arithmetic conversion */
static Type* arith_type(Type* a, Type* b) {
    if (a->kind == TY_DOUBLE || b->kind == TY_DOUBLE) return ty_double;
    if (a->kind == TY_FLOAT || b->kind == TY_FLOAT) return ty_float;
    if (a->kind == TY_LLONG || b->kind == TY_LLONG) {
        /* a long long holds every unsigned int: only unsigned long long wins */
        if ((a->kind == TY_LLONG && a->uns) || (b->kind == TY_LLONG && b->uns)) return ty_ullong;
        return ty_llong;
    }
    if ((a->kind == TY_INT && a->uns) || (b->kind == TY_INT && b->uns)) return ty_uint;
    return ty_int;
}
static Type* value_type(Type* t) {         /* arrays decay, functions become pointers */
    if (t->kind == TY_ARRAY) return pointer_to(t->base);
    if (t->kind == TY_FUNC) return pointer_to(t);
    return t;
}

static Node* new_cast(Node* e, Type* ty, Tok* t) {
    Node* n = new_node(N_CAST, t); n->a = e; n->ty = ty; return n;
}

/* The constant `e` (a number) as a value of type `ty`. */
static Node* cast_const(Node* e, Type* ty, Tok* t) {
    int from = vclass(e->ty), to = vclass(ty);
    if (to == VC_FP) {
        double v = from == VC_FP ? e->fv : from == VC_LL ? (e->ty->uns ? (double)(unsigned long long)e->llv : (double)e->llv)
                                                         : (e->ty->uns ? (double)(u32)e->val : (double)e->val);
        return new_fnum(v, ty, t);
    }
    long long v;
    if (from == VC_FP) v = (long long)e->fv;           /* truncation, like the conversion */
    else if (from == VC_LL) v = e->llv;
    else v = e->ty->uns ? (long long)(u32)e->val : (long long)e->val;
    if (to == VC_LL) return new_llnum(v, ty, t);
    int i = (int)v;
    if (ty->kind == TY_CHAR) i = ty->uns ? (int)(u8)i : (int)(signed char)i;
    if (ty->kind == TY_SHORT) i = ty->uns ? (int)(unsigned short)i : (int)(short)i;
    Node* r = new_num(i, t); r->ty = ty;
    return r;
}

/* Implicit conversion of a value to `to`: a cast node when the value moves
 * between eax, edx:eax and the x87, or narrows from double to float.
 * Constants are converted at once. */
static Node* conv(Node* e, Type* to) {
    Type* from = value_type(e->ty);
    int cf = vclass(from), ct = vclass(to);
    if (to->kind == TY_VOID || ct == VC_ADDR || cf == VC_ADDR) return e;
    if (cf == ct && !(ct == VC_FP && to->kind != from->kind)) return e;   /* float <-> double: the size changes */
    if (e->kind == N_NUM && to->kind != TY_PTR) return cast_const(e, to, e->tok);
    return new_cast(e, to, e->tok);
}

static void check_value(Node* n) {
    if (n->ty->kind == TY_VOID) error_at(n->tok, "void value not ignored as it ought to be");
}
static void check_scalar(Node* n) {
    check_value(n);
    if (n->ty->kind == TY_STRUCT) error_at(n->tok, "a struct cannot be used here");
}

static Node* new_binary(int kind, Node* a, Node* b, Tok* t) {
    check_scalar(a); check_scalar(b);
    Node* n = new_node(kind, t);
    Type* ta = value_type(a->ty); Type* tb = value_type(b->ty);
    if (kind == N_EQ || kind == N_NE || kind == N_LT || kind == N_LE) {
        n->ty = ty_int;
        if (ta->kind == TY_PTR || tb->kind == TY_PTR) {
            /* a pointer against an integer constant (0) */
            if (vclass(ta) == VC_LL || vclass(ta) == VC_FP) a = conv(a, ty_uint);
            if (vclass(tb) == VC_LL || vclass(tb) == VC_FP) b = conv(b, ty_uint);
            n->uns = 1;
        } else {
            Type* ct = arith_type(ta, tb);
            a = conv(a, ct); b = conv(b, ct);
            n->uns = ct->uns;
        }
        n->a = a; n->b = b;
        return n;
    }
    if (ta->kind == TY_PTR || tb->kind == TY_PTR) error_at(t, "invalid operands (pointer) to this operator");
    if (kind == N_SHL || kind == N_SHR) {
        if (!is_integer(ta) || !is_integer(tb)) error_at(t, "shift of a floating value");
        n->ty = arith_type(ta, ta);
        n->a = conv(a, n->ty);
        n->b = conv(b, tb->kind == TY_LLONG ? ty_int : tb);
        n->uns = n->ty->uns;
        return n;
    }
    n->ty = arith_type(ta, tb);
    if (is_flt(n->ty) && (kind == N_MOD || kind == N_AND || kind == N_OR || kind == N_XOR))
        error_at(t, "invalid operands (floating point) to this operator");
    n->a = conv(a, n->ty); n->b = conv(b, n->ty);
    n->uns = n->ty->uns;
    return n;
}

static Node* fold(Node* n) {
    if (n->a && n->b && n->a->kind == N_NUM && n->b->kind == N_NUM) {
        Type* ot = n->a->ty;               /* the type the operation is done in */
        if (vclass(ot) == VC_FP) {
            double x = n->a->fv, y = n->b->fv, v;
            switch (n->kind) {
                case N_ADD: v = x + y; break;
                case N_SUB: v = x - y; break;
                case N_MUL: v = x * y; break;
                case N_DIV: v = x / y; break;
                case N_EQ: return new_num(x == y, n->tok);
                case N_NE: return new_num(x != y, n->tok);
                case N_LT: return new_num(x < y, n->tok);
                case N_LE: return new_num(x <= y, n->tok);
                default: return n;
            }
            return new_fnum(v, n->ty, n->tok);
        }
        if (vclass(ot) == VC_LL) {
            long long x = n->a->llv, y = n->b->llv, v;
            unsigned long long ux = (unsigned long long)x, uy = (unsigned long long)y;
            switch (n->kind) {
                case N_ADD: v = (long long)(ux + uy); break;
                case N_SUB: v = (long long)(ux - uy); break;
                case N_MUL: v = (long long)(ux * uy); break;
                case N_AND: v = x & y; break;
                case N_OR: v = x | y; break;
                case N_XOR: v = x ^ y; break;
                case N_SHL: v = (long long)(ux << (n->b->val & 63)); break;
                case N_SHR: v = n->uns ? (long long)(ux >> (n->b->val & 63)) : x >> (n->b->val & 63); break;
                case N_EQ: return new_num(x == y, n->tok);
                case N_NE: return new_num(x != y, n->tok);
                case N_LT: return new_num(n->uns ? ux < uy : x < y, n->tok);
                case N_LE: return new_num(n->uns ? ux <= uy : x <= y, n->tok);
                default: return n;                 /* division: left to the program */
            }
            return new_llnum(v, n->ty, n->tok);
        }
    }
    if (n->a && n->b && n->a->kind == N_NUM && n->b->kind == N_NUM && vclass(n->a->ty) == VC_INT && vclass(n->b->ty) == VC_INT) {
        int x = n->a->val, y = n->b->val, v;
        u32 ux = (u32)x, uy = (u32)y;
        switch (n->kind) {
            case N_ADD: v = x + y; break;
            case N_SUB: v = x - y; break;
            case N_MUL: v = (int)(ux * uy); break;
            case N_DIV: if (!y) return n; v = n->uns ? (int)(ux / uy) : x / y; break;
            case N_MOD: if (!y) return n; v = n->uns ? (int)(ux % uy) : x % y; break;
            case N_AND: v = x & y; break;
            case N_OR: v = x | y; break;
            case N_XOR: v = x ^ y; break;
            case N_SHL: v = (int)(ux << (y & 31)); break;
            case N_SHR: v = n->uns ? (int)(ux >> (y & 31)) : x >> (y & 31); break;
            case N_EQ: v = x == y; break;
            case N_NE: v = x != y; break;
            case N_LT: v = n->uns ? ux < uy : x < y; break;
            case N_LE: v = n->uns ? ux <= uy : x <= y; break;
            default: return n;
        }
        Node* r = new_num(v, n->tok); r->ty = n->ty;
        return r;
    }
    return n;
}

static Node* new_add(Node* a, Node* b, Tok* t) {
    check_scalar(a); check_scalar(b);
    Type* ta = value_type(a->ty); Type* tb = value_type(b->ty);
    if (is_arith(ta) && is_arith(tb)) return fold(new_binary(N_ADD, a, b, t));
    if (ta->kind == TY_PTR && tb->kind == TY_PTR) error_at(t, "cannot add two pointers");
    if (is_flt(ta) || is_flt(tb)) error_at(t, "invalid operands (pointer and floating) to '+'");
    if (is_integer(ta)) { Node* x = a; a = b; b = x; Type* y = ta; ta = tb; tb = y; }
    if (tb->kind == TY_LLONG) b = conv(b, ty_int);
    if (ta->base->kind == TY_VOID || ta->base->kind == TY_FUNC) ; /* gcc extension: size 1 */
    else if (ta->base->size == 0 && ta->base->kind == TY_STRUCT) error_at(t, "arithmetic on a pointer to an incomplete struct");
    int sz = (ta->base->kind == TY_VOID || ta->base->kind == TY_FUNC) ? 1 : ta->base->size;
    Node* m = (sz == 1) ? b : fold(new_binary(N_MUL, b, new_num(sz, t), t));
    Node* n = new_node(N_ADD, t); n->a = a; n->b = m; n->ty = ta;
    return n;
}
static Node* new_sub(Node* a, Node* b, Tok* t) {
    check_scalar(a); check_scalar(b);
    Type* ta = value_type(a->ty); Type* tb = value_type(b->ty);
    if (is_arith(ta) && is_arith(tb)) return fold(new_binary(N_SUB, a, b, t));
    if (ta->kind == TY_PTR && is_flt(tb)) error_at(t, "invalid operands (pointer and floating) to '-'");
    if (ta->kind == TY_PTR && is_integer(tb)) {
        if (tb->kind == TY_LLONG) b = conv(b, ty_int);
        int sz = (ta->base->kind == TY_VOID || ta->base->kind == TY_FUNC) ? 1 : ta->base->size;
        Node* m = (sz == 1) ? b : fold(new_binary(N_MUL, b, new_num(sz, t), t));
        Node* n = new_node(N_SUB, t); n->a = a; n->b = m; n->ty = ta;
        return n;
    }
    if (ta->kind == TY_PTR && tb->kind == TY_PTR) {
        Node* d = new_node(N_SUB, t); d->a = a; d->b = b; d->ty = ty_int;
        int sz = ta->base->size > 0 ? ta->base->size : 1;
        if (sz == 1) return d;
        Node* q = new_node(N_DIV, t); q->a = d; q->b = new_num(sz, t); q->ty = ty_int;
        return q;
    }
    error_at(t, "invalid operands to '-'");
    return 0;
}

static int is_lvalue(Node* n) {
    return n->kind == N_VAR || n->kind == N_DEREF || n->kind == N_MEMBER ||
           (n->kind == N_COMMA && is_lvalue(n->b));
}
static void check_lvalue(Node* n, Tok* t) {
    if (!is_lvalue(n) || (n->kind == N_VAR && n->var->kind != S_VAR)) error_at(t, "lvalue required (cannot assign to this)");
    if (n->ty->kind == TY_ARRAY) error_at(t, "cannot assign to an array");
}

static int g_inline_depth, g_inline_floor, g_inline_fail, g_inline_unit;
static int g_count_calls;                   /* -P: every function counts its calls (see -M) */
static Sym* g_cur_fn;                       /* the function being compiled */
static Node* new_assign(Node* a, Node* b, Tok* t) {
    check_lvalue(a, t);
    check_value(b);
    if (a->ty->kind == TY_STRUCT || b->ty->kind == TY_STRUCT) {
        if (a->ty != b->ty && !(a->ty->kind == TY_STRUCT && b->ty->kind == TY_STRUCT && a->ty->size == b->ty->size && a->ty->mem == b->ty->mem))
            error_at(t, "incompatible types in struct assignment");
    } else {
        if (a->ty->kind == TY_PTR && is_flt(value_type(b->ty))) error_at(t, "assigning a floating value to a pointer");
        b = conv(b, a->ty);
    }
    Node* n = new_node(N_ASSIGN, t); n->a = a; n->b = b; n->ty = a->ty;
    return n;
}

/* ------------------------------------------------------------------ */
/* Code generation                                                     */
/* ------------------------------------------------------------------ */
static Sym* g_exit_sp;                      /* saved stack of the entry stub */
static Sym* g_fpcw;                         /* the x87 control word at entry (low half) and it set to chop (high) */
static int g_in_function;                   /* parsing a function body */

static void gen_expr(Node* n);
static void gen_test(Node* n);
static void gen_discard(Node* n);

static void load(Type* ty) {
    switch (ty->kind) {
        case TY_ARRAY: case TY_STRUCT: case TY_FUNC: return;
        case TY_CHAR: e3(0x0F, ty->uns ? 0xB6 : 0xBE, 0x00); return;
        case TY_SHORT: e3(0x0F, ty->uns ? 0xB7 : 0xBF, 0x00); return;
        case TY_LLONG: e3(0x8B, 0x50, 0x04); e2(0x8B, 0x00); return;   /* mov edx,[eax+4]; mov eax,[eax] */
        case TY_FLOAT: e2(0xD9, 0x00); return;                          /* fld dword [eax] */
        case TY_DOUBLE: e2(0xDD, 0x00); return;                         /* fld qword [eax] */
        default: e2(0x8B, 0x00); return;
    }
}
static void cast_reg(Type* ty) {
    if (ty->kind == TY_CHAR) e3(0x0F, ty->uns ? 0xB6 : 0xBE, 0xC0);
    else if (ty->kind == TY_SHORT) e3(0x0F, ty->uns ? 0xB7 : 0xBF, 0xC0);
}
/* store the value to [ecx]; a floating value stays on the x87 stack */
static void store(Type* ty) {
    switch (ty->kind) {
        case TY_CHAR: e2(0x88, 0x01); return;
        case TY_SHORT: e3(0x66, 0x89, 0x01); return;
        case TY_LLONG: e2(0x89, 0x01); e3(0x89, 0x51, 0x04); return;   /* mov [ecx],eax; mov [ecx+4],edx */
        case TY_FLOAT: e2(0xD9, 0x11); return;                          /* fst dword [ecx] */
        case TY_DOUBLE: e2(0xDD, 0x11); return;                         /* fst qword [ecx] */
        case TY_STRUCT:
            e2(0x89, 0xCA);                 /* mov edx, ecx */
            e1(0x56); e1(0x57);             /* push esi; push edi */
            e2(0x89, 0xC6);                 /* mov esi, eax */
            e2(0x89, 0xD7);                 /* mov edi, edx */
            e1(0xB9); e4((u32)ty->size);    /* mov ecx, size */
            e2(0xF3, 0xA4);                 /* rep movsb */
            e1(0x5F); e1(0x5E);             /* pop edi; pop esi */
            e2(0x89, 0xD0);                 /* mov eax, edx */
            return;
        default: e2(0x89, 0x01); return;
    }
}

/* Floating constants live in the data section (0 and 1 have instructions). */
static int g_fconst_off[512];
static double g_fconst_val[512];
static int g_nfconst;
static int fconst_data(double v) {
    for (int i = 0; i < g_nfconst; ++i)
        if (k_memeq((const char*)&g_fconst_val[i], (const char*)&v, 8)) return g_fconst_off[i];
    int off = data_alloc(8, 8);
    k_memcpy(g_data + off, &v, 8);
    if (g_nfconst < 512) { g_fconst_val[g_nfconst] = v; g_fconst_off[g_nfconst++] = off; }
    return off;
}
static void e_fconst(double v) {
    const double zero = 0.0;
    if (k_memeq((const char*)&v, (const char*)&zero, 8)) { e2(0xD9, 0xEE); return; }   /* fldz */
    if (v == 1.0) { e2(0xD9, 0xE8); return; }                                         /* fld1 */
    e2(0xDD, 0x05); e_abs(0, SEC_DATA, fconst_data(v));                                /* fld qword [k] */
}
static void fp_pop(void) { e2(0xDD, 0xD8); }                 /* fstp st(0) */
static void fp_spill(void) { e3(0x83, 0xEC, 8); e3(0xDD, 0x1C, 0x24); }  /* sub esp,8; fstp qword [esp] */

/* Converts the value just computed from type `from` to type `to`. An
 * explicit cast to a floating type also drops the x87's extra precision. */
/* Whether a float expression's value on the x87 is a float already: loaded
   from a float, or times or over a power of two (exact but for overflow,
   which the x87 would keep anyway) */
static int fp_pow2(Node* n) {
    if (n->kind == N_CAST && n->a->kind == N_NUM) n = n->a;
    if (n->kind != N_NUM) return 0;
    double v = vclass(n->ty) == VC_FP ? n->fv : (double)n->val;
    if (v < 0) v = -v;
    if (v == 0) return 0;
    while (v >= 2) v /= 2;
    while (v < 1) v *= 2;
    return v == 1;
}
static int float_exact(Node* n) {
    if (n->ty->kind != TY_FLOAT) return 0;
    switch (n->kind) {
        case N_VAR: case N_MEMBER: case N_DEREF: return 1;
        case N_NUM: return 1;
        case N_NEG: return float_exact(n->a);
        case N_MUL: return (float_exact(n->a) && fp_pow2(n->b)) || (fp_pow2(n->a) && float_exact(n->b));
        case N_DIV: return float_exact(n->a) && fp_pow2(n->b);
        default: return 0;
    }
}
/* At entry: the x87 control word as the system set it, and the same with
   rounding set to chop, for the casts to integers */
#ifdef KOS_KCC_USER_COMPILER                    /* the kernel's kcc has no floating point */
static void gen_fpcw_init(void) {
    e2(0xD9, 0x3D); e_abs(g_fpcw, 0, 0);        /* fnstcw [fpcw] */
    e2(0x66, 0xA1); e_abs(g_fpcw, 0, 0);        /* mov ax,[fpcw] */
    e3(0x80, 0xCC, 0x0C);                       /* or ah,0x0C */
    e2(0x66, 0xA3); e_abs(g_fpcw, 0, 2);        /* mov [fpcw+2],ax */
}
#endif
static void gen_conv(Type* from, Type* to, int exact) {
    int cf = vclass(from), ct = vclass(to);
    if (ct == VC_VOID) { if (cf == VC_FP) fp_pop(); return; }
    if (cf == VC_ADDR || ct == VC_ADDR) return;
    if (cf == VC_FP && ct != VC_FP) {
        /* truncate: the x87 rounds, so switch it to chop for one store (both
           control words were worked out at entry) */
        e3(0x83, 0xEC, 8);                  /* sub esp,8 */
        e2(0xD9, 0x2D); e_abs(g_fpcw, 0, 2);    /* fldcw [chop] */
        e3(0xDF, 0x3C, 0x24);               /* fistp qword [esp] */
        e2(0xD9, 0x2D); e_abs(g_fpcw, 0, 0);    /* fldcw [as it was] */
        e1(0x58); e1(0x5A);                 /* pop eax; pop edx */
        if (ct == VC_INT) cast_reg(to);
        return;
    }
    if (ct == VC_FP) {
        if (cf == VC_LL) {
            e1(0x52); e1(0x50);             /* push edx; push eax */
            e3(0xDF, 0x2C, 0x24);           /* fild qword [esp] */
            e3(0x83, 0xC4, 8);
            if (from->uns) {                /* the top bit was taken as a sign: add 2^64 */
                static int two64 = -1;
                if (two64 < 0 || g_dlen <= two64) {
                    two64 = data_alloc(4, 4);
                    put32(g_data + two64, 0x5F800000u);
                }
                e2(0x85, 0xD2); e2(0x79, 0x06);           /* test edx,edx; jns +6 */
                e2(0xD8, 0x05); e_abs(0, SEC_DATA, two64);  /* fadd dword [2^64] */
            }
        } else if (cf == VC_FP) {
            if (!exact) return;
        } else if (from->uns && from->size == 4) {
            e2(0x6A, 0x00); e1(0x50);       /* push 0; push eax */
            e3(0xDF, 0x2C, 0x24);           /* fild qword [esp] */
            e3(0x83, 0xC4, 8);
        } else {
            e1(0x50);
            e3(0xDB, 0x04, 0x24);           /* fild dword [esp] */
            e3(0x83, 0xC4, 4);
        }
        if (exact || to->kind == TY_FLOAT) {
            if (to->kind == TY_FLOAT) {
                e3(0x83, 0xEC, 4); e3(0xD9, 0x1C, 0x24); e3(0xD9, 0x04, 0x24); e3(0x83, 0xC4, 4);
            } else if (exact) {
                fp_spill(); e3(0xDD, 0x04, 0x24); e3(0x83, 0xC4, 8);
            }
        }
        return;
    }
    if (ct == VC_LL) {
        if (cf != VC_LL) { if (from->uns || from->kind == TY_PTR) e2(0x31, 0xD2); else e1(0x99); }
        return;
    }
    cast_reg(to);                           /* to int, from int or long long */
}

/* ---- Direct operands ----
   kcc keeps every value in eax (edx:eax, st0) and the left operand of a
   binary operator on the stack. These shortcuts name a variable whose
   address is fixed ([ebp+disp] or a static address, members of such
   structs included) or a constant right in the instruction instead. */
static void binop(int kind, int uns);
/* ---- Register allocation ----
   A function is compiled twice. The first pass counts how often (weighted by
   loop depth) each local is used and sees which have their address taken;
   the three busiest int or pointer locals then live in ebx, esi and edi for
   the second pass, which is the code kept. Locals are matched between the
   passes by their order of declaration. */
#define MAX_RA 2048
static int g_ra_pass;                       /* 1 counting, 2 with registers, 0 neither */
static int g_ra_seq;
static int g_ra_uses[MAX_RA];
static int g_ra_lo[MAX_RA], g_ra_hi[MAX_RA], g_ra_decl[MAX_RA];   /* code positions of the first pass */
static int g_ra_loops[512][2], g_ra_nloops;
static void ra_loop(int top, int end) {
    if (g_ra_pass == 1 && g_ra_nloops < 512) { g_ra_loops[g_ra_nloops][0] = top; g_ra_loops[g_ra_nloops][1] = end; ++g_ra_nloops; }
}
static u8 g_ra_bad[MAX_RA];
static u8 g_ra_reg[MAX_RA];
#ifdef KCC_RA_TRACE
static int g_ra_name[MAX_RA];
#endif
static int g_brk_depth, g_cont_depth;
static int is_word(Type* t);
static void ra_new_local(Sym* s) {
    s->seq = g_ra_seq++;
    s->reg = 0;
    if (s->seq >= MAX_RA) return;
    if (g_ra_pass == 1) {
        g_ra_uses[s->seq] = 0; g_ra_bad[s->seq] = !is_word(s->ty);
        g_ra_decl[s->seq] = g_clen; g_ra_lo[s->seq] = 0x7FFFFFFF; g_ra_hi[s->seq] = -1;
#ifdef KCC_RA_TRACE
        g_ra_name[s->seq] = s->name;
#endif
    }
    else if (g_ra_pass == 2) s->reg = g_ra_reg[s->seq];
}
static void ra_bad(Sym* s) { if (s->local && g_ra_pass == 1 && s->seq < MAX_RA) g_ra_bad[s->seq] = 1; }
static void ra_use(Sym* s) {
    if (g_ra_pass != 1 || s->seq >= MAX_RA) return;
    int d = g_cont_depth > 4 ? 4 : g_cont_depth;
    g_ra_uses[s->seq] += 1 << (3 * d);
    if (g_clen < g_ra_lo[s->seq]) g_ra_lo[s->seq] = g_clen;
    if (g_clen > g_ra_hi[s->seq]) g_ra_hi[s->seq] = g_clen;
}
enum { AM_NONE, AM_LOCAL, AM_STATIC, AM_REG };
typedef struct { int mode; Sym* sym; int off; } Am;
static Am addr_mode(Node* n) {
    Am am = {AM_NONE, 0, 0};
    if (n->kind == N_VAR && n->var->kind == S_VAR) {
        am.mode = n->var->reg ? AM_REG : n->var->local ? AM_LOCAL : AM_STATIC;
        am.sym = n->var;
    } else if (n->kind == N_MEMBER) {
        am = addr_mode(n->a);
        am.off += n->off;
    } else if (n->kind == N_DEREF) {
        /* an element of an array at a fixed address: a[k] with k constant, *a */
        Node* p = n->a;
        Node* k = 0;
        if (p->kind == N_ADD && p->b->kind == N_NUM && vclass(p->b->ty) == VC_INT) { k = p->b; p = p->a; }
        if (p->ty->kind == TY_ARRAY) {
            am = addr_mode(p);
            if (am.mode == AM_REG) am.mode = AM_NONE;
            if (k) am.off += k->val;
        }
    }
    return am;
}
/* ModR/M with the register field `reg` and the operand's address (+ extra) */
static void e_am(int reg, Am am, int extra) {
    if (am.mode == AM_REG) {
        if (extra || am.off) error_at(g_cur_tok, "internal error: register operand");
        e1((u8)(0xC0 | reg << 3 | am.sym->reg));
        return;
    }
    if (am.mode == AM_LOCAL) {
        ra_use(am.sym); e1(0x85 | reg << 3); e4((u32)(am.sym->offset + am.off + extra)); }
    else { e1(0x05 | reg << 3); e_abs(am.sym, 0, am.off + extra); }
}
static int is_word(Type* t) { return vclass(t) == VC_INT && t->kind != TY_CHAR && t->kind != TY_SHORT && t->size == 4; }
/* An int-class operand an instruction can take: 1 a constant, 2 a variable */
static int int_operand(Node* n, Am* am) {
    if (n->kind == N_NUM && vclass(n->ty) == VC_INT) return 1;
    if (!is_word(n->ty)) return 0;
    *am = addr_mode(n);
    return am->mode != AM_NONE ? 2 : 0;
}
/* A floating operand in memory: a float or double variable, or a constant */
static int fp_operand(Node* n, Am* am, int* wide) {
    if (n->kind == N_NUM && vclass(n->ty) == VC_FP) {
        am->mode = AM_STATIC; am->sym = 0; am->off = 0; *wide = 1;
        return 1;
    }
    if (vclass(n->ty) != VC_FP) return 0;
    *am = addr_mode(n);
    *wide = n->ty->kind == TY_DOUBLE;
    return am->mode != AM_NONE;
}
static void e_fp_am(int op_reg, Node* n, Am am) {     /* the x87 memory form for fp_operand */
    if (n->kind == N_NUM) { e1(0x05 | op_reg << 3); e_abs(0, SEC_DATA, fconst_data(n->fv)); }
    else e_am(op_reg, am, 0);
}
/* eax = the operand (int_operand) */
static void load_operand(Node* n, Am am) {
    if (n->kind == N_NUM) { if (n->val) { e1(0xB8); e4((u32)n->val); } else e2(0x31, 0xC0); }
    else { e1(0x8B); e_am(0, am, 0); }
}
/* The word variable whose value eax holds because it was just stored */
static int g_stored_end = -1;
static Am g_stored;
static int g_stored_ll;                     /* edx:eax holds it, a long long */
static int stored_here(Am am, int ll) {
    return g_stored_end == g_clen && g_barrier != g_clen && g_stored_ll == ll && g_stored.mode == am.mode &&
           g_stored.sym == am.sym && g_stored.off == am.off;
}
/* Loads a variable of a fixed address straight from it */
static void load_am(Type* ty, Am am) {
    if ((is_word(ty) || ty->kind == TY_LLONG) && stored_here(am, ty->kind == TY_LLONG))
        return;                                 /* eax (edx:eax) still holds it */
    switch (ty->kind) {
        case TY_ARRAY: case TY_STRUCT: case TY_FUNC:
            if (am.mode == AM_LOCAL) { ra_bad(am.sym); e1(0x8D); e_am(0, am, 0); }   /* lea eax */
            else { e1(0xB8); e_abs(am.sym, 0, am.off); }
            return;
        case TY_CHAR: e2(0x0F, ty->uns ? 0xB6 : 0xBE); e_am(0, am, 0); return;
        case TY_SHORT: e2(0x0F, ty->uns ? 0xB7 : 0xBF); e_am(0, am, 0); return;
        case TY_LLONG: e1(0x8B); e_am(2, am, 4); e1(0x8B); e_am(0, am, 0); return;
        case TY_FLOAT: e1(0xD9); e_am(0, am, 0); return;
        case TY_DOUBLE: e1(0xDD); e_am(0, am, 0); return;
        default: e1(0x8B); e_am(0, am, 0); return;
    }
}
/* Stores the value just computed (eax, edx:eax or st0, which stays) */
static void store_am(Type* ty, Am am) {
    switch (ty->kind) {
        case TY_CHAR: e1(0x88); e_am(0, am, 0); return;
        case TY_SHORT: e2(0x66, 0x89); e_am(0, am, 0); return;
        case TY_LLONG:
            e1(0x89); e_am(0, am, 0); e1(0x89); e_am(2, am, 4);
            g_stored = am; g_stored_end = g_clen; g_stored_ll = 1;
            return;
        case TY_FLOAT: e1(0xD9); e_am(2, am, 0); return;           /* fst dword */
        case TY_DOUBLE: e1(0xDD); e_am(2, am, 0); return;          /* fst qword */
        default:
            e1(0x89); e_am(0, am, 0);
            if (is_word(ty)) { g_stored = am; g_stored_end = g_clen; g_stored_ll = 0; }
            return;
    }
}
/* Loads from [eax + disp] */
static void load_disp(Type* ty, int disp) {
    if (!disp) { load(ty); return; }
    switch (ty->kind) {
        case TY_ARRAY: case TY_STRUCT: case TY_FUNC: e1(0x05); e4((u32)disp); return;
        case TY_CHAR: e3(0x0F, ty->uns ? 0xB6 : 0xBE, 0x80); e4((u32)disp); return;
        case TY_SHORT: e3(0x0F, ty->uns ? 0xB7 : 0xBF, 0x80); e4((u32)disp); return;
        case TY_LLONG: e2(0x8B, 0x90); e4((u32)disp + 4); e2(0x8B, 0x80); e4((u32)disp); return;
        case TY_FLOAT: e2(0xD9, 0x80); e4((u32)disp); return;
        case TY_DOUBLE: e2(0xDD, 0x80); e4((u32)disp); return;
        default: e2(0x8B, 0x80); e4((u32)disp); return;
    }
}
/* ---- Memory operands of register variables ----
   [base + index * scale + disp] with base and index locals kept in
   registers: p->x, p[i], p[i].x in one instruction. */
/* pre: a pointer variable loaded into ecx, the base; or pren, a pointer
   expression gen_ecx works out into ecx */
typedef struct { int base, idx, scale, disp; Am pre; struct Node* pren; } Mem;
static int gen_ecx(Node* n, int emit);
static int reg_word(Node* n) {                    /* the register of a register variable, or -1 */
    if (n->kind == N_VAR && n->var->reg && is_word(n->ty)) return n->var->reg;
    return -1;
}
static int mem_form(Node* n, Mem* m) {            /* n: an address */
    int r = reg_word(n);
    m->pre.mode = AM_NONE;
    m->pren = 0;
    if (r >= 0) { m->base = r; m->idx = -1; m->scale = 0; m->disp = 0; return 1; }
    if (n->kind == N_CAST && (n->ty->kind == TY_PTR || is_word(n->ty)) && is_word(value_type(n->a->ty))) return mem_form(n->a, m);
    if (n->kind == N_ADD || n->kind == N_SUB) {
        if (n->b->kind == N_NUM && vclass(n->b->ty) == VC_INT) {
            if (!mem_form(n->a, m)) return 0;
            m->disp += n->kind == N_ADD ? n->b->val : -n->b->val;
            return 1;
        }
        if (n->kind != N_ADD) return 0;
        Am pre = {AM_NONE, 0, 0};
        Node* pren = 0;
        if ((r = reg_word(n->a)) < 0) {             /* a pointer in memory: loaded into ecx first */
            if (!is_word(n->a->ty)) return 0;
            pre = addr_mode(n->a);
            if (pre.mode != AM_LOCAL && pre.mode != AM_STATIC) {
                /* or worked out there: p->rows[i] */
                pre.mode = AM_NONE;
                if (value_type(n->a->ty)->kind != TY_PTR || !gen_ecx(n->a, 0)) return 0;
                pren = n->a;
            }
            r = 1;
        }
        Node* x = n->b;
        int sc = 0, ri;
        if (x->kind == N_MUL && x->b->kind == N_NUM && vclass(x->b->ty) == VC_INT) {
            u32 k = (u32)x->b->val;
            sc = k == 1 ? 0 : k == 2 ? 1 : k == 4 ? 2 : k == 8 ? 3 : -1;
            x = x->a;
        } else if (x->kind == N_SHL && x->b->kind == N_NUM && (u32)x->b->val <= 3) {
            sc = x->b->val;
            x = x->a;
        }
        if (sc < 0 || (ri = reg_word(x)) < 0) return 0;
        m->base = r; m->idx = ri; m->scale = sc; m->disp = 0; m->pre = pre; m->pren = pren;
        return 1;
    }
    return 0;
}
static int lv_form(Node* n, Mem* m) {             /* n: an lvalue */
    if (n->kind == N_DEREF) return mem_form(n->a, m);
    if (n->kind == N_MEMBER && n->a->kind != N_VAR) {
        if (!lv_form(n->a, m)) return 0;
        m->disp += n->off;
        return 1;
    }
    return 0;
}
static void mem_pre(Mem m) {
    if (m.pre.mode != AM_NONE) { e1(0x8B); e_am(1, m.pre, 0); }   /* mov ecx,[p] */
    else if (m.pren) gen_ecx(m.pren, 1);
}
static void e_mem(int reg, Mem m, int extra) {
    int d = m.disp + extra;
    int mod = d == 0 ? 0 : (d >= -128 && d <= 127) ? 1 : 2;
    if (m.idx < 0) e1((u8)(mod << 6 | reg << 3 | m.base));
    else { e1((u8)(mod << 6 | reg << 3 | 4)); e1((u8)(m.scale << 6 | m.idx << 3 | m.base)); }
    if (mod == 1) e1((u8)d);
    else if (mod == 2) e4((u32)d);
}
static void load_mem(Type* ty, Mem m, int reg) {  /* reg: 0 eax, 1 ecx (int classes only) */
    switch (ty->kind) {
        case TY_ARRAY: case TY_STRUCT: case TY_FUNC: e1(0x8D); e_mem(reg, m, 0); return;
        case TY_CHAR: e2(0x0F, ty->uns ? 0xB6 : 0xBE); e_mem(reg, m, 0); return;
        case TY_SHORT: e2(0x0F, ty->uns ? 0xB7 : 0xBF); e_mem(reg, m, 0); return;
        case TY_LLONG: e1(0x8B); e_mem(2, m, 4); e1(0x8B); e_mem(0, m, 0); return;
        case TY_FLOAT: e1(0xD9); e_mem(0, m, 0); return;
        case TY_DOUBLE: e1(0xDD); e_mem(0, m, 0); return;
        default: e1(0x8B); e_mem(reg, m, 0); return;
    }
}
static void store_mem(Type* ty, Mem m) {
    switch (ty->kind) {
        case TY_CHAR: e1(0x88); e_mem(0, m, 0); return;
        case TY_SHORT: e2(0x66, 0x89); e_mem(0, m, 0); return;
        case TY_LLONG: e1(0x89); e_mem(0, m, 0); e1(0x89); e_mem(2, m, 4); return;
        case TY_FLOAT: e1(0xD9); e_mem(2, m, 0); return;
        case TY_DOUBLE: e1(0xDD); e_mem(2, m, 0); return;
        default: e1(0x89); e_mem(0, m, 0); return;
    }
}

static int log2_exact(u32 v) {
    for (int i = 0; i < 31; ++i) if (v == (1u << i)) return i;
    return -1;
}
/* eax = eax op operand (an int_operand) */
static void int_op_operand(int kind, int uns, Node* b, Am am) {
    if (b->kind == N_NUM) {
        u32 v = (u32)b->val;
        int sh = log2_exact(v);
        switch (kind) {
            case N_ADD: if (v) { e1(0x05); e4(v); } return;
            case N_SUB: if (v) { e1(0x2D); e4(v); } return;
            case N_AND: e1(0x25); e4(v); return;
            case N_OR: e1(0x0D); e4(v); return;
            case N_XOR: e1(0x35); e4(v); return;
            case N_MUL:
                if (sh >= 0) { if (sh) e3(0xC1, 0xE0, (u8)sh); return; }
                e2(0x69, 0xC0); e4(v); return;                      /* imul eax,eax,imm */
            case N_SHL: e3(0xC1, 0xE0, (u8)(v & 31)); return;
            case N_SHR: e3(0xC1, uns ? 0xE8 : 0xF8, (u8)(v & 31)); return;
            case N_DIV: if (uns && sh >= 0) { if (sh) e3(0xC1, 0xE8, (u8)sh); return; } break;
            case N_MOD: if (uns && sh >= 0) { e1(0x25); e4(v - 1); return; } break;
            case N_EQ: case N_NE: case N_LT: case N_LE: {
                int cc = kind == N_EQ ? 0x94 : kind == N_NE ? 0x95 : kind == N_LT ? (uns ? 0x92 : 0x9C) : (uns ? 0x96 : 0x9E);
                e1(0x3D); e4(v); e3(0x0F, cc, 0xC0); e3(0x0F, 0xB6, 0xC0);
                return;
            }
        }
        e1(0xB9); e4(v);                                            /* mov ecx,imm */
        binop(kind, uns);
        return;
    }
    switch (kind) {
        case N_ADD: e1(0x03); e_am(0, am, 0); return;
        case N_SUB: e1(0x2B); e_am(0, am, 0); return;
        case N_AND: e1(0x23); e_am(0, am, 0); return;
        case N_OR: e1(0x0B); e_am(0, am, 0); return;
        case N_XOR: e1(0x33); e_am(0, am, 0); return;
        case N_MUL: e2(0x0F, 0xAF); e_am(0, am, 0); return;
        case N_EQ: case N_NE: case N_LT: case N_LE: {
            int cc = kind == N_EQ ? 0x94 : kind == N_NE ? 0x95 : kind == N_LT ? (uns ? 0x92 : 0x9C) : (uns ? 0x96 : 0x9E);
            e1(0x3B); e_am(0, am, 0); e3(0x0F, cc, 0xC0); e3(0x0F, 0xB6, 0xC0);
            return;
        }
    }
    e1(0x8B); e_am(1, am, 0);                                       /* mov ecx,operand */
    binop(kind, uns);
}
/* ---- Values computed in ecx alone ----
   A small expression of variables, constants, member and pointer loads,
   computed straight into ecx so that eax (and edx, st0) keep their value:
   the right operand of a binary operator, or the address an assignment
   stores to, need no push and pop then. */
static int is_intreg(Type* t) { return vclass(t) == VC_INT && t->size <= 4; }
/* the address of n into ecx */
static int addr_ecx(Node* n, int emit);
static int gen_ecx(Node* n, int emit) {
    Am am;
    switch (n->kind) {
        case N_NUM:
            if (vclass(n->ty) != VC_INT) return 0;
            if (emit) { e1(0xB9); e4((u32)n->val); }
            return 1;
        case N_VAR: case N_MEMBER: case N_DEREF: {
            Type* ty = n->ty;
            if (ty->kind == TY_ARRAY || ty->kind == TY_FUNC) return addr_ecx(n, emit);
            if (!is_intreg(ty)) return 0;
            am = addr_mode(n);
            if (am.mode != AM_NONE) {
                if (!emit) return 1;
                if (ty->kind == TY_CHAR) { e2(0x0F, ty->uns ? 0xB6 : 0xBE); e_am(1, am, 0); }
                else if (ty->kind == TY_SHORT) { e2(0x0F, ty->uns ? 0xB7 : 0xBF); e_am(1, am, 0); }
                else { e1(0x8B); e_am(1, am, 0); }
                return 1;
            }
            {
                Mem m;
                if (lv_form(n, &m)) { if (emit) { mem_pre(m); load_mem(ty, m, 1); } return 1; }
            }
            if (!addr_ecx(n, emit)) return 0;
            if (emit) {
                if (ty->kind == TY_CHAR) e3(0x0F, ty->uns ? 0xB6 : 0xBE, 0x09);
                else if (ty->kind == TY_SHORT) e3(0x0F, ty->uns ? 0xB7 : 0xBF, 0x09);
                else e2(0x8B, 0x09);                                /* mov ecx,[ecx] */
            }
            return 1;
        }
        case N_CAST:
            if (is_intreg(n->ty) && n->ty->size == 4 && n->a->ty->kind == TY_LLONG) {   /* the low word */
                am = addr_mode(n->a);
                if (am.mode == AM_NONE) return 0;
                if (emit) { e1(0x8B); e_am(1, am, 0); }
                return 1;
            }
            if (!is_intreg(n->ty) || !is_intreg(value_type(n->a->ty))) return 0;
            if (n->ty->size < 4 && n->ty->size < value_type(n->a->ty)->size) return 0;
            return gen_ecx(n->a, emit);
        case N_ADDR: return addr_ecx(n->a, emit);
        case N_ADD: case N_SUB: case N_MUL: case N_AND: case N_OR: case N_XOR: case N_SHL: case N_SHR: {
            if (!is_intreg(n->ty) || n->ty->size != 4) return 0;
            if (!is_intreg(value_type(n->a->ty)) || !is_intreg(value_type(n->b->ty))) return 0;
            int kb = 0;
            if ((n->kind == N_ADD || n->kind == N_MUL || n->kind == N_AND || n->kind == N_OR || n->kind == N_XOR) &&
                n->b->kind != N_NUM && is_word(n->a->ty) && addr_mode(n->a).mode != AM_NONE && gen_ecx(n->b, 0)) {
                /* b in ecx, then ecx op= a (pointer + scaled index) */
                if (!emit) return 1;
                gen_ecx(n->b, 1);
                am = addr_mode(n->a);
                static const u8 opa[] = {0x03, 0x0F, 0x23, 0x0B, 0x33};
                int i = n->kind == N_ADD ? 0 : n->kind == N_MUL ? 1 : n->kind == N_AND ? 2 : n->kind == N_OR ? 3 : 4;
                if (i == 1) e2(0x0F, 0xAF); else e1(opa[i]);
                e_am(1, am, 0);
                return 1;
            }
            if (n->b->kind == N_NUM) kb = 1;
            else if (is_word(n->b->ty) && addr_mode(n->b).mode != AM_NONE && n->kind != N_SHL && n->kind != N_SHR) kb = 2;
            if (!kb || !gen_ecx(n->a, 0)) return 0;
            if (!emit) return 1;
            gen_ecx(n->a, 1);
            if (kb == 1) {
                u32 v = (u32)n->b->val;
                switch (n->kind) {
                    case N_ADD: if (v) { e2(0x81, 0xC1); e4(v); } break;
                    case N_SUB: if (v) { e2(0x81, 0xE9); e4(v); } break;
                    case N_AND: e2(0x81, 0xE1); e4(v); break;
                    case N_OR: e2(0x81, 0xC9); e4(v); break;
                    case N_XOR: e2(0x81, 0xF1); e4(v); break;
                    case N_MUL: {
                        int sh = log2_exact(v);
                        if (sh > 0) e3(0xC1, 0xE1, (u8)sh);
                        else if (sh < 0) { e2(0x69, 0xC9); e4(v); }
                        break;
                    }
                    case N_SHL: e3(0xC1, 0xE1, (u8)(v & 31)); break;
                    case N_SHR: e3(0xC1, n->uns ? 0xE9 : 0xF9, (u8)(v & 31)); break;
                }
            } else {
                am = addr_mode(n->b);
                static const u8 opc[] = {0x03, 0x2B, 0x23, 0x0B, 0x33};
                int i = n->kind == N_ADD ? 0 : n->kind == N_SUB ? 1 : n->kind == N_AND ? 2 : n->kind == N_OR ? 3 : n->kind == N_XOR ? 4 : -1;
                if (i >= 0) { e1(opc[i]); e_am(1, am, 0); }
                else { e2(0x0F, 0xAF); e_am(1, am, 0); }            /* imul ecx,[var] */
            }
            return 1;
        }
        default: return 0;
    }
}
static int addr_ecx(Node* n, int emit) {
    Am am = addr_mode(n);
    if (am.mode == AM_REG) return 0;
    {
        Mem m;
        if (lv_form(n, &m)) { if (emit) { mem_pre(m); e1(0x8D); e_mem(1, m, 0); } return 1; }   /* lea ecx,[...] */
    }
    if (am.mode != AM_NONE) {
        if (!emit) return 1;
        if (am.mode == AM_LOCAL) { ra_bad(am.sym); e1(0x8D); e_am(1, am, 0); }   /* lea ecx,[ebp+d] */
        else { e1(0xB9); e_abs(am.sym, 0, am.off); }
        return 1;
    }
    switch (n->kind) {
        case N_DEREF: return gen_ecx(n->a, emit);
        case N_MEMBER:
            if (!addr_ecx(n->a, emit)) return 0;
            if (emit && n->off) { e2(0x81, 0xC1); e4((u32)n->off); }
            return 1;
        case N_STR:
            if (emit) { e1(0xB9); e_abs(0, SEC_DATA, n->off); }
            return 1;
        default: return 0;
    }
}

/* ---- long long shortcuts ---- */
/* A long long operand in memory: 1 a constant, 2 a variable */
static int ll_operand(Node* n, Am* am) {
    if (n->kind == N_NUM && vclass(n->ty) == VC_LL) return 1;
    if (n->ty->kind != TY_LLONG) return 0;
    *am = addr_mode(n);
    return am->mode != AM_NONE ? 2 : 0;
}
/* edx:eax op= operand, for add sub and or xor; 0 when it cannot */
static int ll_op_operand(int kind, Node* b, Am am) {
    int lo, hi;                                   /* the /r of the 0x81 form, the opcodes of [mem] */
    switch (kind) {
        case N_ADD: lo = 0; hi = 2; break;        /* add, adc */
        case N_SUB: lo = 5; hi = 3; break;        /* sub, sbb */
        case N_AND: lo = 4; hi = 4; break;
        case N_OR: lo = 1; hi = 1; break;
        case N_XOR: lo = 6; hi = 6; break;
        default: return 0;
    }
    if (b->kind == N_NUM) {
        u32 vl = (u32)b->llv, vh = (u32)((unsigned long long)b->llv >> 32);
        e2(0x81, (u8)(0xC0 | lo << 3)); e4(vl);
        e2(0x81, (u8)(0xC2 | hi << 3)); e4(vh);
    } else {
        e1((u8)(lo << 3 | 3)); e_am(0, am, 0);   /* op eax,[lo] */
        e1((u8)(hi << 3 | 3)); e_am(2, am, 4);   /* op edx,[hi] */
    }
    return 1;
}
/* edx:eax shifted by a constant */
static void ll_shift_const(int kind, int uns, int k) {
    k &= 63;
    if (!k) return;
    if (kind == N_SHL) {
        if (k < 32) { e3(0x0F, 0xA4, 0xC2); e1((u8)k); e3(0xC1, 0xE0, (u8)k); }    /* shld edx,eax,k; shl eax,k */
        else { e2(0x89, 0xC2); if (k > 32) e3(0xC1, 0xE2, (u8)(k - 32)); e2(0x31, 0xC0); }
    } else if (k < 32) {
        e3(0x0F, 0xAC, 0xD0); e1((u8)k);                                           /* shrd eax,edx,k */
        e3(0xC1, uns ? 0xEA : 0xFA, (u8)k);                                         /* shr/sar edx,k */
    } else {
        e2(0x89, 0xD0);                                                             /* mov eax,edx */
        if (k > 32) e3(0xC1, uns ? 0xE8 : 0xF8, (u8)(k - 32));
        if (uns) e2(0x31, 0xD2); else e3(0xC1, 0xFA, 31);
    }
}
/* A 32-bit value widened to long long: 1 signed, 2 unsigned, 0 not */
static int widened(Node* n) {
    if (n->kind == N_NUM) {
        if (vclass(n->ty) != VC_LL) return 0;
        if (n->llv >= -0x7FFFFFFFLL - 1 && n->llv <= 0x7FFFFFFFLL) return 1;
        return 0;
    }
    if (n->kind != N_CAST || n->ty->kind != TY_LLONG) return 0;
    Type* f = value_type(n->a->ty);
    if (vclass(f) != VC_INT) return 0;
    return (f->uns && f->size == 4) || f->kind == TY_PTR ? 2 : 1;
}
static Node* narrow(Node* n) {                     /* the 32-bit value of a widened() */
    if (n->kind == N_NUM) {
        Node* m = new_num((int)n->llv, n->tok);
        return m;
    }
    return n->a;
}

/* Floating values kept on the x87 stack while the right operand is worked
   out: only when it calls nothing (a callee may use the whole stack) and
   the stack stays shallow */
static int g_fpdepth;
static int no_calls(Node* n) {
    if (!n) return 1;
    if (n->kind == N_CALL || n->kind == N_BUILTIN || n->kind == N_EXIT) return 0;
    if (n->kind == N_STR || n->kind == N_NUM || n->kind == N_VAR) return 1;
    return no_calls(n->a) && no_calls(n->b) && (n->kind != N_COND || no_calls(n->c));
}
static int fp_keep_ok(Node* b) { return g_fpdepth < 5 && no_calls(b); }

/* Whether working out n leaves edx alone: int and pointer arithmetic,
   loads, stores and jumps only (no division, call, long long or floating
   value anywhere in it). Then a left operand waits in edx, not on the stack */
static int g_edx_busy;
static int edx_free(Node* n) {
    if (!n) return 1;
    Type* t = value_type(n->ty);
    if (t->kind != TY_PTR && (vclass(t) != VC_INT || t->kind == TY_LLONG)) return 0;
    switch (n->kind) {
        case N_NUM: case N_STR: return 1;
        case N_VAR: return n->var->kind == S_VAR || n->var->kind == S_FUNC;
        case N_MEMBER: case N_DEREF: case N_ADDR: case N_NOT: case N_BNOT: case N_NEG: case N_INC:
            return edx_free(n->a);
        case N_CAST: return (value_type(n->a->ty)->kind == TY_PTR || (vclass(value_type(n->a->ty)) == VC_INT &&
                             value_type(n->a->ty)->kind != TY_LLONG)) && edx_free(n->a);
        case N_ADD: case N_SUB: case N_MUL: case N_AND: case N_OR: case N_XOR: case N_SHL: case N_SHR:
        case N_EQ: case N_NE: case N_LT: case N_LE: case N_LOGAND: case N_LOGOR: case N_COMMA:
            return edx_free(n->a) && edx_free(n->b);
        case N_ASSIGN:
            return n->a->ty->kind != TY_STRUCT && edx_free(n->a) && edx_free(n->b);
        case N_OPASSIGN:
            return n->val != N_DIV && n->val != N_MOD && edx_free(n->a) && edx_free(n->b);
        case N_COND: return edx_free(n->c) && edx_free(n->a) && edx_free(n->b);
        default: return 0;
    }
}
/* eax = a, ecx = b for a binary operation whose operands need eax each */
static void gen_pair(Node* a, Node* b) {
    gen_expr(a);
    if (!g_edx_busy && edx_free(b)) {
        e2(0x89, 0xC2);                         /* mov edx,eax */
        g_edx_busy = 1;
        gen_expr(b);
        g_edx_busy = 0;
        e2(0x89, 0xC1); e2(0x89, 0xD0);         /* mov ecx,eax; mov eax,edx */
        return;
    }
    e1(0x50);
    gen_expr(b);
    e2(0x89, 0xC1); e1(0x58);
}

static int commutative(int kind) {
    return kind == N_ADD || kind == N_MUL || kind == N_AND || kind == N_OR || kind == N_XOR || kind == N_EQ || kind == N_NE;
}

/* ---- Conditional jumps ----
   A jump whose target is not known yet is a "chain": the rel32 fields of
   all the jumps to the same place, each holding the next one (+1; 0 ends). */
static int chain_jcc(int cc, int chain) {           /* cc: the 0x0F 0x8x condition */
    e2(0x0F, (u8)(0x80 | cc));
    int p = g_clen;
    e4((u32)chain);
    return p + 1;
}
static int chain_jmp(int chain) {
    e1(0xE9);
    int p = g_clen;
    e4((u32)chain);
    return p + 1;
}
static void chain_patch(int chain, int target) {
    while (chain) {
        int at = chain - 1;
        int next = (int)get32(g_code + at);
        patch(at, target);
        chain = next;
    }
}
static int gen_jump_if(Node* n, int when, int chain);
/* Compares two int operands, leaving only the flags */
static void gen_int_cmp(Node* n) {
    Am am;
    const int ra = reg_word(n->a);
    if (ra >= 0 && int_operand(n->b, &am)) {                        /* a register against b, as it is */
        if (n->b->kind == N_NUM) {
            if (n->b->val == 0) e2(0x85, (u8)(0xC0 | ra << 3 | ra));   /* test reg,reg */
            else { e2(0x81, (u8)(0xF8 | ra)); e4((u32)n->b->val); }   /* cmp reg,imm */
        } else { e1(0x3B); e_am(ra, am, 0); }                      /* cmp reg,b */
        return;
    }
    if (int_operand(n->b, &am)) {
        gen_expr(n->a);
        if (n->b->kind == N_NUM) {
            if (n->b->val == 0) e2(0x85, 0xC0);                      /* test eax,eax */
            else { e1(0x3D); e4((u32)n->b->val); }
        } else { e1(0x3B); e_am(0, am, 0); }
        return;
    }
    if (int_operand(n->a, &am) == 2 && gen_ecx(n->b, 0)) {
        gen_ecx(n->b, 1);
        e1(0x39); e_am(1, am, 0);                                   /* cmp a,ecx */
        return;
    }
    if (int_operand(n->a, &am)) {
        gen_expr(n->b); e2(0x89, 0xC1);
        load_operand(n->a, am);
    } else if (gen_ecx(n->b, 0)) {
        gen_expr(n->a); gen_ecx(n->b, 1);
    } else {
        gen_pair(n->a, n->b);
    }
    e2(0x39, 0xC8);                                                 /* cmp eax,ecx */
}
/* Compares two long longs for gen_jump_if; returns the jcc condition */
static int gen_ll_cmp(Node* n, int when) {
    Am am;
    int k = n->kind;
    int lt = n->uns ? 0x2 : 0xC;                    /* b / l */
    if (k == N_EQ || k == N_NE) {
        int t = ll_operand(n->b, &am);
        Node* other = n->a;
        if (!t && (t = ll_operand(n->a, &am))) { Node* x = n->b; other = x; }
        Node* mem = other == n->a ? n->b : n->a;
        if (t) {
            gen_expr(other);
            e2(0x89, 0xD1);                                         /* mov ecx,edx */
            if (t == 1) {
                e2(0x81, 0xF1); e4((u32)((unsigned long long)mem->llv >> 32));
                e1(0x35); e4((u32)mem->llv);
            } else { e1(0x33); e_am(1, am, 4); e1(0x33); e_am(0, am, 0); }
            e2(0x09, 0xC8);                                         /* or eax,ecx */
        } else {
            gen_expr(n->b); e1(0x52); e1(0x50);
            gen_expr(n->a);
            e3(0x33, 0x04, 0x24); e2(0x33, 0x54); e2(0x24, 0x04);  /* xor eax,[esp]; xor edx,[esp+4] */
            e2(0x09, 0xD0);
            e2(0x8D, 0x64); e2(0x24, 0x08);                         /* lea esp,[esp+8] */
        }
        int eq = (k == N_EQ) == (when != 0);
        return eq ? 0x4 : 0x5;
    }
    /* the flags of x - y: x < y is (j)l / (j)b. a < b is a - b; a <= b is !(b < a). */
    Node* x = k == N_LT ? n->a : n->b;
    Node* y = k == N_LT ? n->b : n->a;
    int t;
    if (!n->uns && y->kind == N_NUM && vclass(y->ty) == VC_LL && y->llv == 0) {   /* x < 0: the sign */
        gen_expr(x);
        e2(0x85, 0xD2);                                             /* test edx,edx */
        return (k == N_LT ? when : !when) ? 0x8 : 0x9;              /* js / jns */
    }
    if ((t = ll_operand(y, &am))) {
        gen_expr(x);
        if (t == 1) { e1(0x3D); e4((u32)y->llv); e2(0x89, 0xD1); e2(0x81, 0xD9); e4((u32)((unsigned long long)y->llv >> 32)); }
        else { e1(0x3B); e_am(0, am, 0); e2(0x89, 0xD1); e1(0x1B); e_am(1, am, 4); }
    } else if ((t = ll_operand(x, &am))) {
        gen_expr(y);
        if (t == 1) { e1(0xB9); e4((u32)x->llv); e2(0x39, 0xC1); e1(0xB9); e4((u32)((unsigned long long)x->llv >> 32)); }
        else { e1(0x8B); e_am(1, am, 0); e2(0x39, 0xC1); e1(0x8B); e_am(1, am, 4); }
        e2(0x19, 0xD1);                                             /* sbb ecx,edx */
    } else {
        gen_expr(y); e1(0x52); e1(0x50);
        gen_expr(x);
        e3(0x3B, 0x04, 0x24); e2(0x1B, 0x54); e2(0x24, 0x04);      /* cmp eax,[esp]; sbb edx,[esp+4] */
        e2(0x8D, 0x64); e2(0x24, 0x08);
    }
    int is_lt = k == N_LT ? when : !when;                           /* jump when x < y */
    return is_lt ? lt : lt ^ 1;
}
/* Jumps (added to `chain`) when the condition is `when` (1 true, 0 false) */
static int gen_jump_if(Node* n, int when, int chain) {
    switch (n->kind) {
        case N_NOT: return gen_jump_if(n->a, !when, chain);
        case N_COMMA: gen_discard(n->a); return gen_jump_if(n->b, when, chain);
        case N_NUM:
            if (vclass(n->ty) != VC_INT) break;
            return (n->val != 0) == (when != 0) ? chain_jmp(chain) : chain;
        case N_COND: {                                  /* c ? a : b, each part a jump of its own */
            if (vclass(value_type(n->ty)) == VC_FP) break;
            int other = gen_jump_if(n->c, 0, 0);
            chain = gen_jump_if(n->a, when, chain);
            int done = jmp_fwd();
            chain_patch(other, g_clen);
            chain = gen_jump_if(n->b, when, chain);
            patch(done, g_clen);
            return chain;
        }
        case N_LOGAND:
            if (when) {
                int skip = gen_jump_if(n->a, 0, 0);
                chain = gen_jump_if(n->b, 1, chain);
                chain_patch(skip, g_clen);
                return chain;
            }
            chain = gen_jump_if(n->a, 0, chain);
            return gen_jump_if(n->b, 0, chain);
        case N_LOGOR:
            if (!when) {
                int skip = gen_jump_if(n->a, 1, 0);
                chain = gen_jump_if(n->b, 0, chain);
                chain_patch(skip, g_clen);
                return chain;
            }
            chain = gen_jump_if(n->a, 1, chain);
            return gen_jump_if(n->b, 1, chain);
        case N_EQ: case N_NE: case N_LT: case N_LE:
            if (vclass(value_type(n->a->ty)) == VC_INT) {
                gen_int_cmp(n);
                int cc;
                switch (n->kind) {
                    case N_EQ: cc = 0x4; break;
                    case N_NE: cc = 0x5; break;
                    case N_LT: cc = n->uns ? 0x2 : 0xC; break;
                    default: cc = n->uns ? 0x6 : 0xE; break;
                }
                return chain_jcc(when ? cc : cc ^ 1, chain);
            }
            if (vclass(value_type(n->a->ty)) == VC_LL) return chain_jcc(gen_ll_cmp(n, when), chain);
            if (vclass(value_type(n->a->ty)) == VC_FP) {
                Am am; int wide;
                if (fp_operand(n->b, &am, &wide)) {
                    gen_expr(n->a);
                    e1(wide ? 0xDD : 0xD9); e_fp_am(0, n->b, am);   /* fld b */
                    e2(0xDE, 0xD9);                                 /* fcompp: b against a */
                } else if (fp_keep_ok(n->b)) {
                    gen_expr(n->a);
                    ++g_fpdepth; gen_expr(n->b); --g_fpdepth;
                    e2(0xDE, 0xD9);
                } else {
                    gen_expr(n->a); fp_spill(); gen_expr(n->b);
                    e3(0xDC, 0x1C, 0x24);                           /* fcomp qword [esp] */
                    e3(0x83, 0xC4, 8);
                }
                e2(0xDF, 0xE0);                                     /* fnstsw ax: C0 b < a, C3 equal, all unordered */
                if (n->kind == N_EQ || n->kind == N_NE) {
                    e3(0x80, 0xE4, 0x45); e3(0x80, 0xFC, 0x40);     /* and ah,0x45; cmp ah,0x40 */
                    int eq = (n->kind == N_EQ) == (when != 0);
                    return chain_jcc(eq ? 0x4 : 0x5, chain);
                }
                e3(0xF6, 0xC4, n->kind == N_LE ? 0x05 : 0x45);      /* test ah: a < b when none, a <= b when not C0 C2 */
                return chain_jcc(when ? 0x4 : 0x5, chain);
            }
            break;
        default: break;
    }
    gen_test(n);
    e2(0x85, 0xC0);
    return chain_jcc(when ? 0x5 : 0x4, chain);
}

static void gen_addr(Node* n) {
    switch (n->kind) {
        case N_VAR:
            if (n->var->reg) error_at(n->tok, "internal error: the address of a register variable");
            if (n->var->kind == S_VAR && n->var->local) { ra_bad(n->var); e2(0x8D, 0x85); e4((u32)n->var->offset); }
            else { e1(0xB8); e_abs(n->var, 0, 0); }
            return;
        case N_DEREF: gen_expr(n->a); return;
        case N_MEMBER:
            gen_addr(n->a);
            if (n->off) { e1(0x05); e4((u32)n->off); }
            return;
        case N_COMMA: gen_discard(n->a); gen_addr(n->b); return;
        case N_STR: e1(0xB8); e_abs(0, SEC_DATA, n->off); return;
        case N_CALL: case N_COND: case N_ASSIGN:
            if (n->ty->kind == TY_STRUCT) { gen_expr(n); return; }   /* a struct value is its address */
            break;
        default: break;
    }
    error_at(n->tok, "this expression has no address");
}

static void binop(int kind, int uns) {
    switch (kind) {
        case N_ADD: e2(0x01, 0xC8); break;
        case N_SUB: e2(0x29, 0xC8); break;
        case N_MUL: e3(0x0F, 0xAF, 0xC1); break;
        case N_DIV: case N_MOD:
            if (uns) { e2(0x31, 0xD2); e2(0xF7, 0xF1); } else { e1(0x99); e2(0xF7, 0xF9); }
            if (kind == N_MOD) e2(0x89, 0xD0);
            break;
        case N_AND: e2(0x21, 0xC8); break;
        case N_OR: e2(0x09, 0xC8); break;
        case N_XOR: e2(0x31, 0xC8); break;
        case N_SHL: e2(0xD3, 0xE0); break;
        case N_SHR: e2(0xD3, uns ? 0xE8 : 0xF8); break;
        case N_EQ: case N_NE: case N_LT: case N_LE: {
            int cc = kind == N_EQ ? 0x94 : kind == N_NE ? 0x95 : kind == N_LT ? (uns ? 0x92 : 0x9C) : (uns ? 0x96 : 0x9E);
            e2(0x39, 0xC8); e3(0x0F, cc, 0xC0); e3(0x0F, 0xB6, 0xC0);
            break;
        }
    }
}

/* A function of the runtime that the generated code calls. */
static Sym* runtime_fn(const char* name, Tok* where) {
    int id = intern_c(name);
    for (int i = 0; i < g_nglobals; ++i)
        if (g_globals[i]->name == id && g_globals[i]->kind == S_FUNC) return g_globals[i];
    error3(where, "the runtime lacks ", name, " (needed for this long long operation)");
    return 0;
}

/* long long division and remainder: a routine emitted once at the end of the
   code. The dividend at [esp+4] (8 bytes), the divisor in edx:eax, ecx the
   mode (bit 0 remainder, bit 1 signed); the result in edx:eax. A divisor of
   32 bits takes two div; a larger one calls the runtime's __kcc_udivmod64
   (the call at byte 0x60). A zero divisor gives 0. Source:
       push ebx; push esi; push edi
       mov esi,[esp+16]; mov edi,[esp+20]; xor ebx,ebx    ; n in edi:esi
       test cl,2; jz U
       test edi,edi; jns 1f; neg esi; adc edi,0; neg edi; mov ebx,3
   1:  test edx,edx; jns U; neg eax; adc edx,0; neg edx; xor ebx,1
   U:  test edx,edx; jnz BIG; test eax,eax; jz ZERO
       push ecx; mov ecx,eax; mov eax,edi; xor edx,edx; div ecx
       mov edi,eax; mov eax,esi; div ecx; pop ecx
       test cl,1; jnz 3f; mov edx,edi; jmp SQ
   3:  mov eax,edx; xor edx,edx; jmp SR
   BIG: push ecx; push edi; push esi; push edx; push eax; mov eax,esp; push eax
       call __kcc_udivmod64; add esp,4; mov ecx,[esp+16]
       test cl,1; jnz 6f; mov eax,[esp]; mov edx,[esp+4]; add esp,20; jmp SQ
   6:  mov eax,[esp+8]; mov edx,[esp+12]; add esp,20; jmp SR
   ZERO: xor eax,eax; xor edx,edx; jmp DONE
   SQ: test bl,1; jz DONE; jmp NEG
   SR: test bl,2; jz DONE
   NEG: neg eax; adc edx,0; neg edx
   DONE: pop edi; pop esi; pop ebx; ret                                   */
static const u8 k_ldivmod[166] = {
    0x53, 0x56, 0x57, 0x8B, 0x74, 0x24, 0x10, 0x8B, 0x7C, 0x24, 0x14, 0x31, 0xDB, 0xF6, 0xC1, 0x02, 0x74, 0x1E, 0x85, 0xFF,
    0x79, 0x0C, 0xF7, 0xDE, 0x83, 0xD7, 0x00, 0xF7, 0xDF, 0xBB, 0x03, 0x00, 0x00, 0x00, 0x85, 0xD2, 0x79, 0x0A, 0xF7, 0xD8,
    0x83, 0xD2, 0x00, 0xF7, 0xDA, 0x83, 0xF3, 0x01, 0x85, 0xD2, 0x75, 0x23, 0x85, 0xC0, 0x74, 0x51, 0x51, 0x89, 0xC1, 0x89,
    0xF8, 0x31, 0xD2, 0xF7, 0xF1, 0x89, 0xC7, 0x89, 0xF0, 0xF7, 0xF1, 0x59, 0xF6, 0xC1, 0x01, 0x75, 0x04, 0x89, 0xFA, 0xEB,
    0x3E, 0x89, 0xD0, 0x31, 0xD2, 0xEB, 0x3F, 0x51, 0x57, 0x56, 0x52, 0x50, 0x89, 0xE0, 0x50, 0xE8, 0x00, 0x00, 0x00, 0x00,
    0x83, 0xC4, 0x04, 0x8B, 0x4C, 0x24, 0x10, 0xF6, 0xC1, 0x01, 0x75, 0x0C, 0x8B, 0x04, 0x24, 0x8B, 0x54, 0x24, 0x04, 0x83,
    0xC4, 0x14, 0xEB, 0x13, 0x8B, 0x44, 0x24, 0x08, 0x8B, 0x54, 0x24, 0x0C, 0x83, 0xC4, 0x14, 0xEB, 0x0D, 0x31, 0xC0, 0x31,
    0xD2, 0xEB, 0x13, 0xF6, 0xC3, 0x01, 0x74, 0x0E, 0xEB, 0x05, 0xF6, 0xC3, 0x02, 0x74, 0x07, 0xF7, 0xD8, 0x83, 0xD2, 0x00,
    0xF7, 0xDA, 0x5F, 0x5E, 0x5B, 0xC3,
};
static Sym* g_ldivmod;                      /* the routine, once a division needs it */
static Sym* runtime_fn(const char* name, Tok* where);
static void emit_ldivmod(void) {
    if (!g_ldivmod) return;
    Sym* slow = runtime_fn("__kcc_udivmod64", g_cur_tok);
    g_ldivmod->offset = g_clen;
    g_ldivmod->defined = 1;
    for (int i = 0; i < (int)sizeof k_ldivmod; ++i) e1(k_ldivmod[i]);
    add_fix(SEC_CODE, F_REL, g_ldivmod->offset + 0x60, slow, 0, 0);
}

/* long long: the left operand at [esp] (8 bytes), the right one in edx:eax */
static void ll_binop(Node* n) {
    switch (n->kind) {
        case N_ADD: e3(0x01, 0x04, 0x24); e2(0x11, 0x54); e2(0x24, 0x04); break;   /* add [esp],eax; adc [esp+4],edx */
        case N_SUB: e3(0x29, 0x04, 0x24); e2(0x19, 0x54); e2(0x24, 0x04); break;   /* sub; sbb */
        case N_AND: e3(0x21, 0x04, 0x24); e2(0x21, 0x54); e2(0x24, 0x04); break;
        case N_OR:  e3(0x09, 0x04, 0x24); e2(0x09, 0x54); e2(0x24, 0x04); break;
        case N_XOR: e3(0x31, 0x04, 0x24); e2(0x31, 0x54); e2(0x24, 0x04); break;
        case N_MUL:
            e2(0x89, 0xC1);                         /* mov ecx,eax          ecx = b.lo */
            e2(0x0F, 0xAF); e2(0x14, 0x24);         /* imul edx,[esp]       b.hi * a.lo */
            e2(0x8B, 0x44); e2(0x24, 0x04);         /* mov eax,[esp+4] */
            e3(0x0F, 0xAF, 0xC1);                   /* imul eax,ecx         a.hi * b.lo */
            e2(0x01, 0xD0);                         /* add eax,edx */
            e2(0x89, 0x44); e2(0x24, 0x04);         /* mov [esp+4],eax */
            e3(0x8B, 0x04, 0x24);                   /* mov eax,[esp] */
            e2(0xF7, 0xE1);                         /* mul ecx              a.lo * b.lo */
            e2(0x03, 0x54); e2(0x24, 0x04);         /* add edx,[esp+4] */
            e3(0x83, 0xC4, 8);
            return;
        case N_DIV: case N_MOD:
            if (!g_ldivmod) { g_ldivmod = new_sym(S_FUNC, intern_c("__kcc_ldivmod"), 0); runtime_fn("__kcc_udivmod64", n->tok); }
            e1(0xB9); e4((u32)((n->kind == N_MOD ? 1 : 0) | (n->uns ? 0 : 2)));   /* mov ecx,mode */
            e1(0xE8); add_fix(SEC_CODE, F_REL, g_clen, g_ldivmod, 0, 0); e4(0);
            e3(0x83, 0xC4, 8);
            return;
        case N_EQ: case N_NE:
            e3(0x33, 0x04, 0x24); e2(0x33, 0x54); e2(0x24, 0x04);   /* xor eax,[esp]; xor edx,[esp+4] */
            e2(0x09, 0xD0);                                         /* or eax,edx */
            e3(0x0F, n->kind == N_EQ ? 0x94 : 0x95, 0xC0);
            e3(0x0F, 0xB6, 0xC0);
            e3(0x83, 0xC4, 8);
            return;
        case N_LT: case N_LE:
            e2(0x39, 0x54); e2(0x24, 0x04);         /* cmp [esp+4],edx      the high halves */
            e2(0x75, 0x08);                         /* jne +8 */
            e3(0x39, 0x04, 0x24);                   /* cmp [esp],eax        equal: the low halves, unsigned */
            e3(0x0F, n->kind == N_LT ? 0x92 : 0x96, 0xC0);
            e2(0xEB, 0x03);
            e3(0x0F, n->uns ? 0x92 : 0x9C, 0xC0);   /* setb / setl */
            e3(0x0F, 0xB6, 0xC0);
            e3(0x83, 0xC4, 8);
            return;
        default: error_at(n->tok, "internal error: long long operation");
    }
    e1(0x58); e1(0x5A);                             /* pop eax; pop edx */
}

/* long long shift: the value in edx:eax, the count in ecx */
static void ll_shift(Node* n) {
    if (n->kind == N_SHL) {
        e3(0x0F, 0xA5, 0xC2); e2(0xD3, 0xE0);       /* shld edx,eax,cl; shl eax,cl */
        e3(0xF6, 0xC1, 0x20); e2(0x74, 0x04);       /* test cl,32; jz +4 */
        e2(0x89, 0xC2); e2(0x31, 0xC0);             /* mov edx,eax; xor eax,eax */
    } else if (n->uns) {
        e3(0x0F, 0xAD, 0xD0); e2(0xD3, 0xEA);       /* shrd eax,edx,cl; shr edx,cl */
        e3(0xF6, 0xC1, 0x20); e2(0x74, 0x04);
        e2(0x89, 0xD0); e2(0x31, 0xD2);             /* mov eax,edx; xor edx,edx */
    } else {
        e3(0x0F, 0xAD, 0xD0); e2(0xD3, 0xFA);       /* shrd eax,edx,cl; sar edx,cl */
        e3(0xF6, 0xC1, 0x20); e2(0x74, 0x05);
        e2(0x89, 0xD0); e3(0xC1, 0xFA, 0x1F);       /* mov eax,edx; sar edx,31 */
    }
}

/* floating: the left operand spilled at [esp] as a double, the right in st(0) */
static void fp_binop(int kind) {
    switch (kind) {
        case N_ADD: e3(0xDC, 0x04, 0x24); break;    /* fadd qword [esp] */
        case N_MUL: e3(0xDC, 0x0C, 0x24); break;    /* fmul */
        case N_SUB: e3(0xDC, 0x2C, 0x24); break;    /* fsubr: [esp] - st0 */
        case N_DIV: e3(0xDC, 0x3C, 0x24); break;    /* fdivr: [esp] / st0 */
        default: {
            /* fcomp: st0 (right) against [esp] (left): C0 right < left,
               C3 equal, all of C0 C2 C3 unordered (a NaN) */
            u32 mask = kind == N_LE ? 0x0500u : 0x4500u;
            u32 want = (kind == N_EQ || kind == N_NE) ? 0x4000u : 0u;
            e3(0xDC, 0x1C, 0x24);                   /* fcomp qword [esp] */
            e2(0xDF, 0xE0);                         /* fnstsw ax */
            e3(0x83, 0xC4, 8);
            e1(0x25); e4(mask);                     /* and eax,mask */
            e1(0x3D); e4(want);                     /* cmp eax,want */
            e3(0x0F, kind == N_NE ? 0x95 : 0x94, 0xC0);
            e3(0x0F, 0xB6, 0xC0);
            return;
        }
    }
    e3(0x83, 0xC4, 8);
}

/* Pushes a copy of the struct whose address is in eax. */
static int push_struct(Type* ty) {
    int size = align_to(ty->size, 4);
    e2(0x81, 0xEC); e4((u32)size);                 /* sub esp,size */
    e1(0x56); e1(0x57);                             /* push esi; push edi */
    e2(0x89, 0xC6);                                 /* mov esi,eax */
    e2(0x8D, 0x7C); e2(0x24, 0x08);                 /* lea edi,[esp+8] */
    e1(0xB9); e4((u32)ty->size);
    e2(0xF3, 0xA4);
    e1(0x5F); e1(0x5E);
    return size;
}

/* cdecl: arguments pushed from the last; floats as 4 bytes, doubles and
 * long longs as 8, structs as a copy. A struct result goes to a temporary
 * of the caller whose address is passed first; the callee returns it. */
static void gen_call(Node* n) {
    Node* fn = n->a;
    int direct = (fn->kind == N_VAR && fn->var->kind == S_FUNC);
    Node* args[64];
    int nargs = 0, total = 0;
    for (Node* a = n->b; a; a = a->next) {
        if (nargs >= 64) error_at(n->tok, "too many arguments");
        args[nargs++] = a;
    }
    for (int i = nargs - 1; i >= 0; --i) {
        Node* a = args[i];
        gen_expr(a);
        Type* t = value_type(a->ty);
        switch (vclass(a->ty)) {
            case VC_LL: e1(0x52); e1(0x50); total += 8; break;
            case VC_FP:
                if (t->kind == TY_FLOAT) { e3(0x83, 0xEC, 4); e3(0xD9, 0x1C, 0x24); total += 4; }
                else { fp_spill(); total += 8; }
                break;
            case VC_ADDR:
                if (a->ty->kind == TY_STRUCT) { total += push_struct(a->ty); break; }
                e1(0x50); total += 4; break;
            default: e1(0x50); total += 4; break;
        }
    }
    if (n->off) { e2(0x8D, 0x85); e4((u32)n->off); e1(0x50); total += 4; }   /* lea eax,[ebp+tmp]; push eax */
    if (direct) { e1(0xE8); add_fix(SEC_CODE, F_REL, g_clen, fn->var, 0, 0); e4(0); }
    else { gen_expr(fn); e2(0xFF, 0xD0); }
    if (total) { e2(0x81, 0xC4); e4((u32)total); }
    if (vclass(n->ty) == VC_INT) cast_reg(n->ty);
}

static void gen_exit_stub(void) {
#ifdef KOS_KCC_USER_COMPILER
    e2(0x89, 0xC3);                    /* mov ebx,eax: code */
    e2(0x81, 0xE3); e4(255);
    e2(0x31, 0xC9); e2(0x31, 0xD2);
    e1(0xB8); e4(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_EXIT));
    e2(0xCD, KOS_SC_VECTOR);
    e2(0xEB, 0xFE);
#else
    e2(0x8B, 0x25); e_abs(g_exit_sp, 0, 0);       /* mov esp, [exit_sp] */
    e1(0x5F); e1(0x5E); e1(0x5B); e1(0x5D); e1(0xC3);
#endif
}

/* Leaves eax non-zero exactly when the value is true. */
static void gen_test(Node* n) {
    gen_expr(n);
    switch (vclass(value_type(n->ty))) {
        case VC_LL: e2(0x09, 0xD0); return;                    /* or eax,edx */
        case VC_FP:
            e2(0xD9, 0xEE); e2(0xDE, 0xD9);                    /* fldz; fcompp */
            e2(0xDF, 0xE0);                                    /* fnstsw ax */
            e1(0x25); e4(0x4500u); e1(0x35); e4(0x4000u);      /* and eax,0x4500; xor eax,0x4000 */
            return;
        default: return;
    }
}
/* A word destination an instruction can name: a variable (Am) or [regs] (Mem) */
typedef struct { int kind; Am am; Mem m; } Dst;   /* kind: 0 none, 1 am, 2 mem */
static int word_dst(Node* n, Dst* d) {
    if (!is_word(n->ty)) return 0;
    d->am = addr_mode(n);
    if (d->am.mode != AM_NONE) { d->kind = 1; return 1; }
    if (lv_form(n, &d->m)) { d->kind = 2; return 1; }
    return 0;
}
static void e_dst(int reg, Dst* d) { if (d->kind == 1) e_am(reg, d->am, 0); else e_mem(reg, d->m, 0); }
static void dst_pre(Dst* d) { if (d->kind == 2) mem_pre(d->m); }
static int pure_expr(Node* n);
/* Whether two lvalues without side effects name the same object */
static int same_lvalue(Node* a, Node* b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return 0;
    switch (a->kind) {
        case N_VAR: return a->var == b->var;
        case N_NUM: return a->val == b->val && a->llv == b->llv;
        case N_MEMBER: return a->off == b->off && same_lvalue(a->a, b->a);
        case N_DEREF: case N_CAST: return a->ty->size == b->ty->size && same_lvalue(a->a, b->a);
        case N_ADD: case N_SUB: case N_MUL: case N_SHL: return same_lvalue(a->a, b->a) && same_lvalue(a->b, b->b);
        default: return 0;
    }
}
/* Statements whose value is not used: stores, adds and steps straight to
   their destination, the value never in eax */
static void gen_discard(Node* n) {
    Dst d;
    switch (n->kind) {
        case N_COMMA: gen_discard(n->a); gen_discard(n->b); return;
        case N_INC:
            if (word_dst(n->a, &d)) { dst_pre(&d); e1(0x81); e_dst(0, &d); e4((u32)n->val); return; }   /* add [x],step */
            break;
        case N_ASSIGN:
            if (n->a->ty->kind == TY_FLOAT || n->a->ty->kind == TY_DOUBLE) {   /* fstp straight to it */
                const u8 op = n->a->ty->kind == TY_FLOAT ? 0xD9 : 0xDD;
                Am am = addr_mode(n->a);
                Mem m;
                if (am.mode == AM_LOCAL || am.mode == AM_STATIC) { gen_expr(n->b); e1(op); e_am(3, am, 0); return; }
                if (lv_form(n->a, &m)) { gen_expr(n->b); mem_pre(m); e1(op); e_mem(3, m, 0); return; }
                if (addr_ecx(n->a, 0)) { gen_expr(n->b); addr_ecx(n->a, 1); e2(op, 0x19); return; }   /* fstp [ecx] */
            }
            if (n->a->ty->kind == TY_LLONG && n->b->kind == N_NUM && vclass(n->b->ty) == VC_LL) {
                Am am = addr_mode(n->a);
                if (am.mode == AM_LOCAL || am.mode == AM_STATIC) {
                    e1(0xC7); e_am(0, am, 0); e4((u32)n->b->llv);
                    e1(0xC7); e_am(0, am, 4); e4((u32)((unsigned long long)n->b->llv >> 32));
                    return;
                }
            }
            if (word_dst(n->a, &d)) {
                int rb = reg_word(n->b);
                if (n->b->kind == N_NUM && vclass(n->b->ty) == VC_INT) {
                    if (d.kind == 1 && d.am.mode == AM_REG) { e1((u8)(0xB8 + d.am.sym->reg)); e4((u32)n->b->val); }
                    else { dst_pre(&d); e1(0xC7); e_dst(0, &d); e4((u32)n->b->val); }     /* mov dword [x],imm */
                    return;
                }
                if (rb >= 0) { dst_pre(&d); e1(0x89); e_dst(rb, &d); return; }              /* mov [x],reg */
                /* x = x op y (an op= made plain): op [x],y */
                Node* v = n->b;
                const int k = v->kind;
                const int ext = k == N_ADD ? 0 : k == N_OR ? 1 : k == N_AND ? 4 : k == N_SUB ? 5 : k == N_XOR ? 6 : -1;
                if (ext >= 0 && is_word(v->ty) && is_word(v->a->ty) && same_lvalue(v->a, n->a) && pure_expr(n->a)) {
                    const int ry = reg_word(v->b);
                    if (v->b->kind == N_NUM && vclass(v->b->ty) == VC_INT) {
                        dst_pre(&d); e1(0x81); e_dst(ext, &d); e4((u32)v->b->val); return;   /* op [x],imm */
                    }
                    if (ry >= 0) { dst_pre(&d); e1((u8)(ext << 3 | 1)); e_dst(ry, &d); return; }   /* op [x],reg */
                    if (d.kind == 1 && is_word(v->b->ty) && gen_ecx(v->b, 0)) {
                        gen_ecx(v->b, 1);
                        e1((u8)(ext << 3 | 1)); e_dst(1, &d);                                 /* op [x],ecx */
                        return;
                    }
                }
            }
            break;
        case N_OPASSIGN:
            if (word_dst(n->a, &d)) {
                int op = n->val, rb = reg_word(n->b);
                int ext = op == N_ADD ? 0 : op == N_OR ? 1 : op == N_AND ? 4 : op == N_SUB ? 5 : op == N_XOR ? 6 : -1;
                if (n->b->kind == N_NUM && vclass(n->b->ty) == VC_INT) {
                    if (ext >= 0) { dst_pre(&d); e1(0x81); e_dst(ext, &d); e4((u32)n->b->val); return; }
                    if (op == N_SHL || op == N_SHR) {
                        dst_pre(&d);
                        e1(0xC1); e_dst(op == N_SHL ? 4 : n->uns ? 5 : 7, &d); e1((u8)(n->b->val & 31));
                        return;
                    }
                } else if (rb >= 0 && ext >= 0) {
                    dst_pre(&d);
                    e1((u8)(ext << 3 | 1)); e_dst(rb, &d);                          /* op [x],reg */
                    return;
                } else if (ext >= 0 && d.kind == 1 && is_word(n->b->ty) && gen_ecx(n->b, 0)) {
                    gen_ecx(n->b, 1);
                    e1((u8)(ext << 3 | 1)); e_dst(1, &d);                           /* op [x],ecx */
                    return;
                }
            }
            break;
        default: break;
    }
    gen_expr(n);
    if (vclass(n->ty) == VC_FP) fp_pop();
}

static void gen_builtin(Node* n);

static void gen_expr(Node* n) {
    g_cur_tok = n->tok;
    switch (n->kind) {
        case N_NUM:
            switch (vclass(n->ty)) {
                case VC_FP: e_fconst(n->fv); return;
                case VC_LL: e1(0xB8); e4((u32)n->llv); e1(0xBA); e4((u32)((unsigned long long)n->llv >> 32)); return;
                default: e1(0xB8); e4((u32)n->val); return;
            }
        case N_STR: gen_addr(n); return;
        case N_VAR: case N_MEMBER: {
            Am am = addr_mode(n);
            if (am.mode != AM_NONE) { load_am(n->ty, am); return; }
            Mem m;
            if (lv_form(n, &m)) { mem_pre(m); load_mem(n->ty, m, 0); return; }
            if (n->kind == N_MEMBER) { gen_addr(n->a); load_disp(n->ty, n->off); return; }
            gen_addr(n); load(n->ty);
            return;
        }
        case N_DEREF: {
            Am am = addr_mode(n);
            if (am.mode != AM_NONE) { load_am(n->ty, am); return; }        /* a[k] of an array in place */
            Mem m;
            if (lv_form(n, &m)) { mem_pre(m); load_mem(n->ty, m, 0); return; }
            gen_expr(n->a); load(n->ty);
            return;
        }
        case N_ADDR: gen_addr(n->a); return;
        case N_CALL: gen_call(n); return;
        case N_BUILTIN: gen_builtin(n); return;
        case N_ASSIGN: {
            Am am = addr_mode(n->a);
            if (am.mode != AM_NONE && vclass(n->a->ty) != VC_ADDR) {
                gen_expr(n->b);
                store_am(n->a->ty, am);
                if (vclass(n->a->ty) == VC_INT) cast_reg(n->a->ty);
                return;
            }
            Mem m;
            if (vclass(n->a->ty) != VC_ADDR && lv_form(n->a, &m)) {
                gen_expr(n->b);
                mem_pre(m);
                store_mem(n->a->ty, m);
                if (vclass(n->a->ty) == VC_INT) cast_reg(n->a->ty);
                return;
            }
            if (addr_ecx(n->a, 0)) {
                gen_expr(n->b);
                addr_ecx(n->a, 1);
                store(n->a->ty);
                if (vclass(n->a->ty) == VC_INT) cast_reg(n->a->ty);
                return;
            }
            gen_addr(n->a); e1(0x50);
            gen_expr(n->b);
            e1(0x59);
            store(n->a->ty);
            if (vclass(n->a->ty) == VC_INT) cast_reg(n->a->ty);
            return;
        }
        case N_OPASSIGN: {
            Am am = addr_mode(n->a);
            if (am.mode != AM_NONE && is_word(n->a->ty)) {
                Am bm;
                if (int_operand(n->b, &bm)) { load_am(n->a->ty, am); int_op_operand(n->val, n->uns, n->b, bm); }
                else { gen_expr(n->b); e2(0x89, 0xC1); load_am(n->a->ty, am); binop(n->val, n->uns); }
                store_am(n->a->ty, am);
                return;
            }
            gen_addr(n->a); e1(0x50);
            load(n->a->ty); e1(0x50);
            gen_expr(n->b);
            e2(0x89, 0xC1); e1(0x58);
            binop(n->val, n->uns);
            e1(0x59);
            store(n->a->ty);
            cast_reg(n->a->ty);
            return;
        }
        case N_INC: {
            Am am = addr_mode(n->a);
            if (am.mode != AM_NONE && is_word(n->a->ty)) {
                if (n->off) load_am(n->a->ty, am);                  /* post: the old value */
                e1(0x81); e_am(0, am, 0); e4((u32)n->val);           /* add dword [var],step */
                if (!n->off) load_am(n->a->ty, am);
                return;
            }
            gen_addr(n->a);
            e2(0x89, 0xC1);                       /* mov ecx, eax */
            load(n->a->ty);
            if (n->off) e1(0x50);                 /* post: keep the old value */
            e1(0x05); e4((u32)n->val);
            store(n->a->ty);
            if (n->off) e1(0x58); else cast_reg(n->a->ty);
            return;
        }
        case N_ADD: case N_SUB: case N_MUL: case N_DIV: case N_MOD: case N_AND: case N_OR:
        case N_XOR: case N_SHL: case N_SHR: case N_EQ: case N_NE: case N_LT: case N_LE: {
            int c = vclass(value_type(n->a->ty));
            if (c == VC_FP) {
                Am am; int wide;
                static const u8 fop[] = {0, 1, 4, 6};          /* fadd fmul fsub fdiv, st0 op m */
                static const u8 fopr[] = {0, 1, 5, 7};         /* fadd fmul fsubr fdivr, m op st0 */
                int i = n->kind == N_ADD ? 0 : n->kind == N_MUL ? 1 : n->kind == N_SUB ? 2 : n->kind == N_DIV ? 3 : -1;
                if (fp_operand(n->b, &am, &wide)) {
                    gen_expr(n->a);
                    if (i >= 0) { e1(wide ? 0xDC : 0xD8); e_fp_am(fop[i], n->b, am); return; }
                    e1(wide ? 0xDD : 0xD9); e_fp_am(0, n->b, am);   /* fld b: st0 = b, st1 = a */
                    e2(0xDE, 0xD9);                                 /* fcompp: b against a, as fp_binop */
                    e2(0xDF, 0xE0);                                 /* fnstsw ax */
                    {
                        u32 mask = n->kind == N_LE ? 0x0500u : 0x4500u;
                        u32 want = (n->kind == N_EQ || n->kind == N_NE) ? 0x4000u : 0u;
                        e1(0x25); e4(mask); e1(0x3D); e4(want);
                        e3(0x0F, n->kind == N_NE ? 0x95 : 0x94, 0xC0); e3(0x0F, 0xB6, 0xC0);
                    }
                    return;
                }
                if (i >= 0 && fp_operand(n->a, &am, &wide)) {
                    gen_expr(n->b);
                    e1(wide ? 0xDC : 0xD8); e_fp_am(fopr[i], n->a, am);
                    return;
                }
                if (fp_keep_ok(n->b)) {                 /* a stays on the x87 stack */
                    gen_expr(n->a);
                    ++g_fpdepth; gen_expr(n->b); --g_fpdepth;
                    static const u8 fpop[] = {0xC1, 0xC9, 0xE9, 0xF9};   /* faddp fmulp fsubp fdivp st1: st1 op st0 */
                    if (i >= 0) { e2(0xDE, fpop[i]); return; }
                    e2(0xDE, 0xD9);                     /* fcompp: b against a */
                    e2(0xDF, 0xE0);
                    u32 mask = n->kind == N_LE ? 0x0500u : 0x4500u;
                    u32 want = (n->kind == N_EQ || n->kind == N_NE) ? 0x4000u : 0u;
                    e1(0x25); e4(mask); e1(0x3D); e4(want);
                    e3(0x0F, n->kind == N_NE ? 0x95 : 0x94, 0xC0); e3(0x0F, 0xB6, 0xC0);
                    return;
                }
                gen_expr(n->a); fp_spill(); gen_expr(n->b); fp_binop(n->kind);
                return;
            }
            if (c == VC_LL) {
                Am am;
                if ((n->kind == N_SHL || n->kind == N_SHR) && n->b->kind == N_NUM) {
                    gen_expr(n->a);
                    ll_shift_const(n->kind, n->uns, vclass(n->b->ty) == VC_LL ? (int)n->b->llv : n->b->val);
                    return;
                }
                if (n->kind == N_MUL) {
                    int wa = widened(n->a), wb = widened(n->b);
                    if (wa && n->a->kind == N_NUM && n->a->llv >= 0) wa = wb;   /* a constant in 0..2^31 takes either */
                    if (wb && n->b->kind == N_NUM && n->b->llv >= 0) wb = wa;
                    if (wa && wa == wb) {                      /* 32 x 32 -> 64: one imul/mul */
                        Node* x = narrow(n->a); Node* y = narrow(n->b);
                        if (x->kind == N_NUM) { Node* t = x; x = y; y = t; }
                        if (gen_ecx(y, 0)) { gen_expr(x); gen_ecx(y, 1); }
                        else { gen_expr(y); e1(0x50); gen_expr(x); e1(0x59); }
                        e2(0xF7, wa == 1 ? 0xE9 : 0xE1);       /* imul ecx / mul ecx */
                        return;
                    }
                }
                if (ll_operand(n->b, &am)) {
                    gen_expr(n->a);
                    if (ll_op_operand(n->kind, n->b, am)) return;
                    e1(0x52); e1(0x50);
                    if (n->b->kind == N_NUM) { e1(0xB8); e4((u32)n->b->llv); e1(0xBA); e4((u32)((unsigned long long)n->b->llv >> 32)); }
                    else load_am(n->b->ty, am);
                    if (n->kind == N_SHL || n->kind == N_SHR) { e2(0x89, 0xC1); e1(0x58); e1(0x5A); ll_shift(n); }
                    else ll_binop(n);
                    return;
                }
                if (commutative(n->kind) && ll_operand(n->a, &am)) {
                    gen_expr(n->b);
                    if (ll_op_operand(n->kind, n->a, am)) return;
                    e1(0x52); e1(0x50);
                    if (n->a->kind == N_NUM) { e1(0xB8); e4((u32)n->a->llv); e1(0xBA); e4((u32)((unsigned long long)n->a->llv >> 32)); }
                    else load_am(n->a->ty, am);
                    ll_binop(n);
                    return;
                }
                gen_expr(n->a); e1(0x52); e1(0x50);           /* push edx; push eax */
                gen_expr(n->b);
                if (n->kind == N_SHL || n->kind == N_SHR) {
                    e2(0x89, 0xC1); e1(0x58); e1(0x5A);       /* mov ecx,eax; pop eax; pop edx */
                    ll_shift(n);
                } else ll_binop(n);
                return;
            }
            {
                Am am;
                if (int_operand(n->b, &am)) { gen_expr(n->a); int_op_operand(n->kind, n->uns, n->b, am); return; }
                if (int_operand(n->a, &am)) {
                    gen_expr(n->b);
                    if (commutative(n->kind) && n->a->kind != N_NUM) {
                        int_op_operand(n->kind, n->uns, n->a, am);   /* eax = b op a */
                        return;
                    }
                    e2(0x89, 0xC1);
                    load_operand(n->a, am);
                    binop(n->kind, n->uns);
                    return;
                }
                if (gen_ecx(n->b, 0)) { gen_expr(n->a); gen_ecx(n->b, 1); binop(n->kind, n->uns); return; }
            }
            gen_pair(n->a, n->b);
            binop(n->kind, n->uns);
            return;
        }
        case N_LOGAND: case N_LOGOR: {
            int f = gen_jump_if(n, 0, 0);
            e1(0xB8); e4(1); int j = jmp_fwd();
            chain_patch(f, g_clen);
            e2(0x31, 0xC0);
            patch(j, g_clen);
            return;
        }
        case N_NOT: gen_test(n->a); e2(0x85, 0xC0); e3(0x0F, 0x94, 0xC0); e3(0x0F, 0xB6, 0xC0); return;
        case N_BNOT:
            gen_expr(n->a); e2(0xF7, 0xD0);
            if (vclass(n->ty) == VC_LL) e2(0xF7, 0xD2);
            return;
        case N_NEG:
            gen_expr(n->a);
            switch (vclass(n->ty)) {
                case VC_FP: e2(0xD9, 0xE0); return;                                   /* fchs */
                case VC_LL: e2(0xF7, 0xD8); e3(0x83, 0xD2, 0x00); e2(0xF7, 0xDA); return;  /* neg; adc edx,0; neg edx */
                default: e2(0xF7, 0xD8); return;
            }
        case N_COND: {
            int fe = gen_jump_if(n->c, 0, 0);
            gen_expr(n->a); int j = jmp_fwd();
            chain_patch(fe, g_clen);
            gen_expr(n->b);
            patch(j, g_clen);
            return;
        }
        case N_COMMA: gen_discard(n->a); gen_expr(n->b); return;
        case N_CAST: {
            Am am;
            Type* from = value_type(n->a->ty);
            /* an int variable to floating: fild straight from it */
            if (vclass(n->ty) == VC_FP && is_word(from) && !from->uns && int_operand(n->a, &am) == 2 && am.mode != AM_REG) {
                e1(0xDB); e_am(0, am, 0);                           /* fild dword */
                if (n->val || n->ty->kind == TY_FLOAT) gen_conv(n->ty, n->ty, 1);
                return;
            }
            if (vclass(n->ty) == VC_INT && n->ty->size == 4 && from->kind == TY_LLONG && addr_mode(n->a).mode != AM_NONE) {
                am = addr_mode(n->a);
                if (!stored_here(am, 1)) { e1(0x8B); e_am(0, am, 0); }  /* the low word (eax has it when just stored) */
                return;
            }
            gen_expr(n->a);
            /* float to double: exact when the float has no extra precision */
            gen_conv(from, n->ty, n->val && !(from->kind == TY_FLOAT && n->ty->kind != TY_FLOAT && float_exact(n->a)));
            return;
        }
        case N_EXIT: gen_expr(n->a); gen_exit_stub(); return;
    }
    error_at(n->tok, "internal error: unknown expression");
}

static void gen_builtin(Node* n) {
    switch (n->val) {
        case KW_B_SQRT: case KW_B_SQRTF: gen_expr(n->a); e2(0xD9, 0xFA); return;   /* fsqrt */
        case KW_B_FABS: case KW_B_FABSF: gen_expr(n->a); e2(0xD9, 0xE1); return;   /* fabs */
        case KW_B_SIN: gen_expr(n->a); e2(0xD9, 0xFE); return;                     /* fsin */
        case KW_B_COS: gen_expr(n->a); e2(0xD9, 0xFF); return;                     /* fcos */
        case KW_B_ATAN2:                                    /* fpatan: atan(st1 / st0) */
            gen_expr(n->b); fp_spill();
            gen_expr(n->a);
            e3(0xDD, 0x04, 0x24); e3(0x83, 0xC4, 8);        /* fld qword [esp] (x); y is st1 */
            e2(0xD9, 0xF3);
            return;
        case KW_B_UDIV64: case KW_B_UMOD64:                 /* div: the quotient must fit 32 bits */
            gen_expr(n->a); e1(0x52); e1(0x50);
            gen_expr(n->b);
            e2(0x89, 0xC1); e1(0x58); e1(0x5A);
            e2(0xF7, 0xF1);                                 /* div ecx */
            if (n->val == KW_B_UMOD64) e2(0x89, 0xD0);
            return;
        case KW_B_SYSCALL: {                                /* int 0x83: eax op; ebx, ecx, edx */
            Node* op = n->a; Node* a0 = op->next; Node* a1 = a0->next; Node* a2 = a1->next;
            gen_expr(a2); e1(0x50);
            gen_expr(a1); e1(0x50);
            gen_expr(a0); e1(0x50);
            gen_expr(op);
            e1(0x53);                                       /* push ebx */
            e2(0x8B, 0x5C); e2(0x24, 0x04);                 /* mov ebx,[esp+4] */
            e2(0x8B, 0x4C); e2(0x24, 0x08);                 /* mov ecx,[esp+8] */
            e2(0x8B, 0x54); e2(0x24, 0x0C);                 /* mov edx,[esp+12] */
            e2(0xCD, 0x83);
            e1(0x5B);
            e3(0x83, 0xC4, 12);
            return;
        }
    }
    error_at(n->tok, "internal error: unknown builtin");
}

/* ------------------------------------------------------------------ */
/* Constant expressions                                                */
/* ------------------------------------------------------------------ */
typedef struct { Sym* sym; int has_str; int str_off; } Rel;

static int eval_rel(Node* n, Rel* r);
static int eval_addr(Node* n, Rel* r) {
    switch (n->kind) {
        case N_VAR:
            if (n->var->kind == S_VAR && n->var->local) break;
            if (!r) break;
            r->sym = n->var; return 0;
        case N_DEREF: return eval_rel(n->a, r);
        case N_MEMBER: return eval_addr(n->a, r) + n->off;
        case N_STR: if (!r) break; r->has_str = 1; r->str_off = n->off; return 0;
        default: break;
    }
    error_at(n->tok, "initializer element is not constant");
    return 0;
}
static double eval_fp(Node* n);
static int eval_rel(Node* n, Rel* r) {
    if (vclass(value_type(n->ty)) == VC_FP) return (int)(long long)eval_fp(n);
    switch (n->kind) {
        case N_NUM: return n->val;
        case N_STR: return eval_addr(n, r);
        case N_VAR:
            if (n->ty->kind == TY_ARRAY || n->ty->kind == TY_FUNC) return eval_addr(n, r);
            break;
        case N_ADDR: return eval_addr(n->a, r);
        case N_CAST: {
            int v = vclass(value_type(n->a->ty)) == VC_FP ? (int)(long long)eval_fp(n->a) : eval_rel(n->a, r);
            if (n->ty->kind == TY_CHAR) v = n->ty->uns ? (int)(u8)v : (int)(signed char)v;
            if (n->ty->kind == TY_SHORT) v = n->ty->uns ? (int)(unsigned short)v : (int)(short)v;
            return v;
        }
        case N_ADD: {
            Rel r2 = {0, 0, 0};
            int a = eval_rel(n->a, r); int b = eval_rel(n->b, &r2);
            if (r2.sym || r2.has_str) { if (!r || r->sym || r->has_str) break; *r = r2; }
            return a + b;
        }
        case N_SUB: {
            int a = eval_rel(n->a, r); int b = eval_rel(n->b, 0);
            return a - b;
        }
        case N_COND: return eval_rel(n->c, 0) ? eval_rel(n->a, r) : eval_rel(n->b, r);
        case N_COMMA: return eval_rel(n->b, r);
        case N_NOT: return !eval_rel(n->a, 0);
        case N_BNOT: return ~eval_rel(n->a, 0);
        case N_NEG: return -eval_rel(n->a, 0);
        case N_LOGAND: return eval_rel(n->a, 0) && eval_rel(n->b, 0);
        case N_LOGOR: return eval_rel(n->a, 0) || eval_rel(n->b, 0);
        case N_MUL: case N_DIV: case N_MOD: case N_AND: case N_OR: case N_XOR: case N_SHL:
        case N_SHR: case N_EQ: case N_NE: case N_LT: case N_LE: {
            int x = eval_rel(n->a, 0), y = eval_rel(n->b, 0);
            u32 ux = (u32)x, uy = (u32)y;
            switch (n->kind) {
                case N_MUL: return (int)(ux * uy);
                case N_DIV: if (!y) error_at(n->tok, "division by zero"); return n->uns ? (int)(ux / uy) : x / y;
                case N_MOD: if (!y) error_at(n->tok, "division by zero"); return n->uns ? (int)(ux % uy) : x % y;
                case N_AND: return x & y;
                case N_OR: return x | y;
                case N_XOR: return x ^ y;
                case N_SHL: return (int)(ux << (y & 31));
                case N_SHR: return n->uns ? (int)(ux >> (y & 31)) : x >> (y & 31);
                case N_EQ: return x == y;
                case N_NE: return x != y;
                case N_LT: return n->uns ? ux < uy : x < y;
                case N_LE: return n->uns ? ux <= uy : x <= y;
            }
        }
        default: break;
    }
    error_at(n->tok, "expression is not constant");
    return 0;
}

static long long eval_ll(Node* n);
/* A constant floating expression (initializers of floating variables) */
static double eval_fp(Node* n) {
    int c = vclass(value_type(n->ty));
    if (n->kind == N_NUM)
        return c == VC_FP ? n->fv : c == VC_LL ? (n->ty->uns ? (double)(unsigned long long)n->llv : (double)n->llv)
                                               : (n->ty->uns ? (double)(u32)n->val : (double)n->val);
    if (c == VC_LL) return n->ty->uns ? (double)(unsigned long long)eval_ll(n) : (double)eval_ll(n);
    if (c != VC_FP) { int v = eval_rel(n, 0); return n->ty->uns ? (double)(u32)v : (double)v; }
    switch (n->kind) {
        case N_CAST: { double v = eval_fp(n->a); return n->ty->kind == TY_FLOAT ? (double)(float)v : v; }
        case N_NEG: return -eval_fp(n->a);
        case N_ADD: return eval_fp(n->a) + eval_fp(n->b);
        case N_SUB: return eval_fp(n->a) - eval_fp(n->b);
        case N_MUL: return eval_fp(n->a) * eval_fp(n->b);
        case N_DIV: return eval_fp(n->a) / eval_fp(n->b);
        case N_COND: return eval_rel(n->c, 0) ? eval_fp(n->a) : eval_fp(n->b);
        case N_COMMA: return eval_fp(n->b);
        default: break;
    }
    error_at(n->tok, "initializer element is not constant");
    return 0;
}
static long long eval_ll(Node* n) {
    int c = vclass(value_type(n->ty));
    if (n->kind == N_NUM)
        return c == VC_LL ? n->llv : c == VC_FP ? (long long)n->fv : (n->ty->uns ? (long long)(u32)n->val : (long long)n->val);
    if (c == VC_FP) return (long long)eval_fp(n);
    if (c != VC_LL) { int v = eval_rel(n, 0); return n->ty->uns ? (long long)(u32)v : (long long)v; }
    switch (n->kind) {
        case N_CAST: return eval_ll(n->a);
        case N_NEG: return -eval_ll(n->a);
        case N_BNOT: return ~eval_ll(n->a);
        case N_ADD: return eval_ll(n->a) + eval_ll(n->b);
        case N_SUB: return eval_ll(n->a) - eval_ll(n->b);
        case N_MUL: return (long long)((unsigned long long)eval_ll(n->a) * (unsigned long long)eval_ll(n->b));
        case N_AND: return eval_ll(n->a) & eval_ll(n->b);
        case N_OR: return eval_ll(n->a) | eval_ll(n->b);
        case N_XOR: return eval_ll(n->a) ^ eval_ll(n->b);
        case N_SHL: return (long long)((unsigned long long)eval_ll(n->a) << (eval_rel(n->b, 0) & 63));
        case N_SHR: {
            long long a = eval_ll(n->a); int k = eval_rel(n->b, 0) & 63;
            return n->uns ? (long long)((unsigned long long)a >> k) : a >> k;
        }
        case N_COND: return eval_rel(n->c, 0) ? eval_ll(n->a) : eval_ll(n->b);
        case N_COMMA: return eval_ll(n->b);
        default: break;
    }
    error_at(n->tok, "initializer element is not constant");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Parser                                                              */
/* ------------------------------------------------------------------ */
static Tok* cur(void) { return &g_toks[tp]; }
static int is_p(int c) { return g_toks[tp].kind == T_P && g_toks[tp].id == c; }
static int is_p_at(int i, int c) { return g_toks[i].kind == T_P && g_toks[i].id == c; }
static int consume(int c) { if (is_p(c)) { ++tp; return 1; } return 0; }
static const char* pname(int c) {
    static char b[2];
    switch (c) {
        case P_ARROW: return "->";
        case P_ELLIPSIS: return "...";
        default: b[0] = (char)c; b[1] = 0; return b;
    }
}
static void expect(int c) { if (!consume(c)) error3(cur(), "expected '", pname(c), "'"); }
/* A missing ';' is reported at the end of the previous token, like gcc. */
/* Reports a missing token right after the previous one when the next token
   is on another line (where the user forgot it), else at the next token. */
static void error_missing(const char* after_msg, const char* here_msg) {
    if (tp > 0 && g_toks[tp - 1].line != cur()->line) {
        Tok t = g_toks[tp - 1];
        t.pos = t.pos ? t.pos + t.slen : 0;
        error_at(&t, after_msg);
    }
    error_at(cur(), here_msg);
}
static void expect_semi(void) {
    if (consume(';')) return;
    error_missing("expected ';' after this", "expected ';'");
}
static int kw_of(Tok* t) { return t->kind == T_ID ? g_idents[t->id].kw : 0; }
static int is_kw(int k) { return kw_of(cur()) == k; }
static int consume_kw(int k) { if (is_kw(k)) { ++tp; return 1; } return 0; }

static int is_typename_tok(Tok* t) {
    if (t->kind != T_ID) return 0;
    int k = g_idents[t->id].kw;
    if (k >= KW_VOID && k <= KW_RESTRICT) return 1;
    if (k) return 0;
    Sym* s = find_sym(t->id);
    return s && s->kind == S_TYPEDEF;
}

typedef struct { int is_typedef, is_static, is_extern; } Attr;
static int g_dname;                        /* name found by the last declarator() */
static Tok* g_dtok;

static Type* declarator(Type* ty);
static Type* declspec(Attr* attr);
static int alloc_local(Type* ty);
static Node* assign_expr(void);
static Node* cond_expr(void);
static Node* expr(void);
static Node* cast_expr(void);
static int const_expr(void);

static Type* struct_decl(int is_union) {
    Tok* start = cur();
    int tag = 0;
    if (cur()->kind == T_ID) { tag = cur()->id; ++tp; }
    if (tag && !is_p('{')) {
        Sym* s = g_idents[tag].tag;
        if (s) {
            if (s->ty->kind != TY_STRUCT || s->ty->is_union != is_union) error_id(start, "'", tag, "' is defined as a different kind of tag");
            return s->ty;
        }
        Type* ty = new_type(TY_STRUCT, 0, 1); ty->is_union = is_union;
        Sym* ns = new_sym(S_TAG, tag, ty); ns->is_tag = 1; scope_push_sym(ns);
        return ty;
    }
    Type* ty = 0;
    if (tag) {
        Sym* s = g_idents[tag].tag;
        if (s && in_current_scope(s) && s->ty->kind == TY_STRUCT && !s->ty->complete) ty = s->ty;
        else if (s && in_current_scope(s) && s->ty->complete) error_id(start, "redefinition of struct '", tag, "'");
    }
    if (!ty) {
        ty = new_type(TY_STRUCT, 0, 1); ty->is_union = is_union;
        if (tag) { Sym* ns = new_sym(S_TAG, tag, ty); ns->is_tag = 1; scope_push_sym(ns); }
    }
    expect('{');
    Member head; head.next = 0; Member* last = &head;
    int offset = 0, size = 0, align = 1;
    while (!consume('}')) {
        Attr a = {0, 0, 0};
        Type* base = declspec(&a);
        int first = 1;
        while (!consume(';')) {
            if (!first) expect(',');
            first = 0;
            Type* mt = declarator(base);
            int mname = g_dname;
            if (is_p(':')) error_at(cur(), "bit-fields are not supported");
            if (mt->kind == TY_STRUCT && !mt->complete) error_at(g_dtok ? g_dtok : cur(), "member has incomplete struct type");
            if (mt->kind == TY_ARRAY && mt->len < 0) mt = array_of(mt->base, 0);   /* flexible array member */
            if (g_nmembers >= MAX_MEMBERS) error_at(cur(), "too many struct members");
            Member* m = &g_members[g_nmembers++];
            m->next = 0; m->ty = mt; m->name = mname;
            if (is_union) { m->offset = 0; if (mt->size > size) size = mt->size; }
            else { offset = align_to(offset, mt->align); m->offset = offset; offset += mt->size; }
            if (mt->align > align) align = mt->align;
            last->next = m; last = m;
        }
    }
    ty->mem = head.next;
    ty->align = align;
    ty->size = align_to(is_union ? size : offset, align);
    ty->complete = 1;
    return ty;
}

static Type* enum_decl(void) {
    Tok* start = cur();
    int tag = 0;
    if (cur()->kind == T_ID) { tag = cur()->id; ++tp; }
    if (tag && !is_p('{')) {
        if (!g_idents[tag].tag) error_id(start, "unknown enum '", tag, "'");
        return ty_int;
    }
    expect('{');
    int val = 0;
    while (!consume('}')) {
        if (cur()->kind != T_ID) error_at(cur(), "enumerator name expected");
        int name = cur()->id; Tok* nt = cur(); ++tp;
        if (consume('=')) val = const_expr();
        Sym* s = new_sym(S_ENUM, name, ty_int); s->val = val++; s->tok = nt;
        scope_push_sym(s);
        if (!consume(',')) { expect('}'); break; }
    }
    if (tag) { Sym* ts = new_sym(S_TAG, tag, ty_int); ts->is_tag = 1; scope_push_sym(ts); }
    return ty_int;
}

/* __attribute__((...)) is skipped; only `weak` means something here (a
 * definition that another one replaces). */
static int g_decl_weak;
static void skip_attributes(void) {
    for (;;) {
        if (is_kw(KW_EXTENSION)) { ++tp; continue; }
        if (!is_kw(KW_ATTRIBUTE)) return;
        ++tp;
        expect('(');
        int depth = 1;
        while (depth) {
            if (cur()->kind == T_EOF) error_at(cur(), "unterminated __attribute__");
            if (is_p('(')) ++depth;
            else if (is_p(')')) --depth;
            else if (cur()->kind == T_ID && (k_streq(ident_str(cur()->id), "weak") || k_streq(ident_str(cur()->id), "__weak__")))
                g_decl_weak = 1;
            ++tp;
        }
    }
}

static Type* declspec(Attr* attr) {
    int nvoid = 0, nchar = 0, nshort = 0, nint = 0, nlong = 0, nsigned = 0, nuns = 0, nfloat = 0, ndouble = 0;
    Type* ty = 0;
    Tok* start = cur();
    for (;;) {
        Tok* t = cur();
        int k = kw_of(t);
        if (k == KW_TYPEDEF || k == KW_STATIC || k == KW_EXTERN) {
            if (!attr) error_at(t, "storage class not allowed here");
            if (k == KW_TYPEDEF) attr->is_typedef = 1;
            if (k == KW_STATIC) attr->is_static = 1;
            if (k == KW_EXTERN) attr->is_extern = 1;
            ++tp; continue;
        }
        if (k == KW_CONST || k == KW_VOLATILE || k == KW_INLINE || k == KW_REGISTER || k == KW_AUTO || k == KW_RESTRICT) { ++tp; continue; }
        if (k == KW_ATTRIBUTE || k == KW_EXTENSION) { skip_attributes(); continue; }
        if (k == KW_FLOAT) { ++nfloat; ++tp; continue; }
        if (k == KW_DOUBLE) { ++ndouble; ++tp; continue; }
        if (k == KW_STRUCT || k == KW_UNION) {
            if (ty || nvoid + nchar + nshort + nint + nlong + nsigned + nuns + nfloat + ndouble) error_at(t, "invalid type");
            ++tp; skip_attributes(); ty = struct_decl(k == KW_UNION); continue;
        }
        if (k == KW_ENUM) {
            if (ty) error_at(t, "invalid type");
            ++tp; ty = enum_decl(); continue;
        }
        if (k == KW_VOID) { ++nvoid; ++tp; continue; }
        if (k == KW_CHAR) { ++nchar; ++tp; continue; }
        if (k == KW_BOOL) { ++nchar; ++nuns; ++tp; continue; }
        if (k == KW_SHORT) { ++nshort; ++tp; continue; }
        if (k == KW_INT) { ++nint; ++tp; continue; }
        if (k == KW_LONG) { ++nlong; ++tp; continue; }
        if (k == KW_SIGNED) { ++nsigned; ++tp; continue; }
        if (k == KW_UNSIGNED) { ++nuns; ++tp; continue; }
        if (!k && t->kind == T_ID && !ty && !(nvoid + nchar + nshort + nint + nlong + nsigned + nuns + nfloat + ndouble)) {
            Sym* s = find_sym(t->id);
            if (s && s->kind == S_TYPEDEF) { ty = s->ty; ++tp; continue; }
        }
        break;
    }
    if (ty) {
        if (nvoid + nchar + nshort + nint + nlong + nsigned + nuns + nfloat + ndouble) error_at(start, "invalid combination of types");
        return ty;
    }
    if (nfloat || ndouble) {
        if (nvoid + nchar + nshort + nint + nsigned + nuns || nfloat + ndouble > 1 || nlong > 1 || (nlong && nfloat))
            error_at(start, "invalid floating type");
        return nfloat ? ty_float : ty_double;          /* long double is double */
    }
    if (nlong > 2) error_at(start, "invalid type (long long long)");
    if (nsigned && nuns) error_at(start, "both signed and unsigned");
    if (nlong == 2) { if (nvoid + nchar + nshort) error_at(start, "invalid type"); return nuns ? ty_ullong : ty_llong; }
    if (nvoid) { if (nchar + nshort + nint + nlong + nsigned + nuns) error_at(start, "invalid type"); return ty_void; }
    if (nchar) { if (nshort + nint + nlong) error_at(start, "invalid type"); return nuns ? ty_uchar : ty_char; }
    if (nshort) { if (nlong) error_at(start, "invalid type"); return nuns ? ty_ushort : ty_short; }
    if (nint + nlong + nsigned + nuns) return nuns ? ty_uint : ty_int;
    error_at(start, "type name expected");
    return 0;
}

static Type* func_params(Type* ret) {
    Type* fn = func_type(ret);
    if (is_kw(KW_VOID) && is_p_at(tp + 1, ')')) { tp += 2; return fn; }
    if (consume(')')) { fn->oldstyle = 1; return fn; }
    Type head; head.next = 0; Type* last = &head;
    for (;;) {
        if (consume(P_ELLIPSIS)) { fn->variadic = 1; expect(')'); break; }
        Attr a = {0, 0, 0};
        Type* base = declspec(&a);
        Type* pt = declarator(base);
        int name = g_dname; Tok* nt = g_dtok;
        if (pt->kind == TY_ARRAY) pt = pointer_to(pt->base);
        else if (pt->kind == TY_FUNC) pt = pointer_to(pt);
        else pt = copy_type(pt);
        pt->name = name; pt->name_tok = nt;
        if (pt->kind == TY_STRUCT && !pt->complete) error_at(nt ? nt : cur(), "parameter has an incomplete struct type");
        if (pt->kind == TY_VOID) error_at(cur(), "parameter of type void");
        last->next = pt; last = pt;
        ++fn->nparams;
        if (consume(')')) break;
        expect(',');
    }
    fn->params = head.next;
    return fn;
}

static Type* type_suffix(Type* ty) {
    if (consume('(')) {
        if (ty->kind == TY_FUNC) error_at(cur(), "function returning a function");
        if (ty->kind == TY_ARRAY) error_at(cur(), "function returning an array");
        return func_params(ty);
    }
    if (consume('[')) {
        int len = -1;
        if (!is_p(']')) {
            Tok* t = cur();
            len = const_expr();
            if (len < 0) error_at(t, "array size is negative");
        }
        expect(']');
        ty = type_suffix(ty);
        if (ty->kind == TY_STRUCT && !ty->complete) error_at(cur(), "array of incomplete struct");
        if (ty->kind == TY_ARRAY && ty->len < 0) error_at(cur(), "array has incomplete element type");
        return array_of(ty, len);
    }
    return ty;
}

/* Declarator; the name is optional (abstract declarators in casts). */
static Type* declarator(Type* ty) {
    while (consume('*')) {
        ty = pointer_to(ty);
        while (is_kw(KW_CONST) || is_kw(KW_VOLATILE) || is_kw(KW_RESTRICT)) ++tp;
    }
    if (is_p('(') && (is_p_at(tp + 1, '*') || is_p_at(tp + 1, '(') ||
                      (g_toks[tp + 1].kind == T_ID && !is_typename_tok(&g_toks[tp + 1])))) {
        int start = tp;
        Type dummy; k_memset(&dummy, 0, sizeof(dummy)); dummy.kind = TY_INT; dummy.size = 4; dummy.align = 4;
        ++tp;
        declarator(&dummy);
        expect(')');
        ty = type_suffix(ty);
        int end = tp;
        tp = start + 1;
        Type* r = declarator(ty);
        expect(')');
        tp = end;
        return r;
    }
    int name = 0; Tok* nt = 0;
    skip_attributes();
    if (cur()->kind == T_ID && !g_idents[cur()->id].kw) { name = cur()->id; nt = cur(); ++tp; }
    ty = type_suffix(ty);
    skip_attributes();
    g_dname = name; g_dtok = nt;
    return ty;
}

static Type* type_name(void) {
    Type* base = declspec(0);
    Type* t = declarator(base);
    if (g_dname) error_at(g_dtok, "unexpected name in type");
    return t;
}

/* Primary and postfix ------------------------------------------------- */
static Node* string_literal(void) {
    Tok* t = cur();
    int total = 0, i = tp;
    while (g_toks[i].kind == T_STR) total += g_toks[i++].len;
    int off = data_alloc(total + 1, 1);
    int o = off;
    while (cur()->kind == T_STR) { k_memcpy(g_data + o, cur()->str, cur()->len); o += cur()->len; ++tp; }
    g_data[o] = 0;
    Node* n = new_node(N_STR, t); n->off = off; n->ty = array_of(ty_char, total + 1);
    return n;
}

static Member* find_member(Type* st, int name) {
    for (Member* m = st->mem; m; m = m->next) if (m->name == name) return m;
    return 0;
}
static Node* member_access(Node* s, Tok* t) {
    if (s->ty->kind != TY_STRUCT) error_at(t, "member access on something that is not a struct");
    if (!s->ty->complete) error_at(t, "struct is incomplete here");
    if (cur()->kind != T_ID) error_at(cur(), "member name expected");
    Member* m = find_member(s->ty, cur()->id);
    if (!m) error_id(cur(), "no member named '", cur()->id, "'");
    ++tp;
    Node* n = new_node(N_MEMBER, t); n->a = s; n->off = m->offset; n->ty = m->ty;
    return n;
}

static Node* new_deref(Node* e, Tok* t) {
    Type* vt = value_type(e->ty);
    if (vt->kind != TY_PTR) error_at(t, "cannot dereference a non-pointer");
    if (vt->base->kind == TY_VOID) error_at(t, "cannot dereference a void pointer");
    if (vt->base->kind == TY_FUNC) return e;      /* *fn is fn */
    Node* n = new_node(N_DEREF, t); n->a = e; n->ty = vt->base;
    return n;
}

/* ---- Inlining ----
   A static function whose body is only declarations with initializers and
   expression statements ending in one return (tint8, clamp, channel...) is
   expanded at its calls: a comma expression that assigns the arguments to
   new locals named as the parameters, then runs the body. The body's
   tokens are parsed again at the call; if a name in them would now mean a
   local of the caller, the call stays a call. */
static int simple_body(int at) {                 /* at: the '{' */
    int depth = 0, last_return = -1;
    for (int i = at + 1; i < at + 200; ++i) {
        Tok* k = &g_toks[i];
        if (k->kind == T_EOF) return 0;
        const int stmt_start = is_p_at(i - 1, ';') || is_p_at(i - 1, '{');
        if (k->kind == T_P) {
            if (k->id == '{') return 0;
            if (k->id == '(') ++depth;
            if (k->id == ')') --depth;
            if (k->id == '}') {
                /* it ends with a return of its own, and nothing after it */
                if (last_return < 0 || !is_p_at(i - 1, ';')) return 0;
                for (int j = last_return; j < i - 1; ++j) if (is_p_at(j, ';')) return 0;
                return 1;
            }
            continue;
        }
        switch (kw_of(k)) {
            case KW_RETURN: if (stmt_start) last_return = i; break;
            case KW_IF: if (!stmt_start) return 0; break;   /* if (c) return x; / if (c) x = e; */
            case KW_STRUCT: case KW_UNION: {
                /* a local of a struct type named before, or of one defined
                   right there without a tag: union { double d; int i[2]; } u; */
                if (is_p_at(i + 1, '{')) {
                    int d = 0, j = i + 1;
                    for (; g_toks[j].kind != T_EOF; ++j) {
                        if (is_p_at(j, '{')) ++d;
                        else if (is_p_at(j, '}') && --d == 0) break;
                    }
                    if (g_toks[j].kind == T_EOF) return 0;
                    i = j;
                } else if (g_toks[i + 1].kind != T_ID || is_p_at(i + 2, '{')) return 0;
                break;
            }
            case KW_ELSE: case KW_WHILE: case KW_DO: case KW_FOR: case KW_SWITCH: case KW_CASE:
            case KW_DEFAULT: case KW_GOTO: case KW_BREAK: case KW_CONTINUE: case KW_STATIC: case KW_TYPEDEF:
            case KW_EXTERN: case KW_ENUM: case KW_VA_START: case KW_VA_ARG:
                return 0;
            default: break;
        }
    }
    return 0;
}
static Node* comma(Node* a, Node* b, Tok* t);
/* An expression without side effects (and no call) */
static int pure_expr(Node* n) {
    if (!n) return 1;
    switch (n->kind) {
        case N_NUM: case N_VAR: case N_STR: return 1;
        case N_MEMBER: case N_DEREF: case N_ADDR: case N_CAST: case N_NOT: case N_BNOT: case N_NEG: return pure_expr(n->a);
        case N_ADD: case N_SUB: case N_MUL: case N_DIV: case N_MOD: case N_AND: case N_OR: case N_XOR: case N_SHL:
        case N_SHR: case N_EQ: case N_NE: case N_LT: case N_LE: case N_LOGAND: case N_LOGOR: case N_COMMA:
            return pure_expr(n->a) && pure_expr(n->b);
        case N_COND: return pure_expr(n->a) && pure_expr(n->b) && pure_expr(n->c);
        default: return 0;
    }
}
static int is_assign_tok(Tok* k) {
    if (k->kind != T_P) return 0;
    switch (k->id) {
        case '=': case P_ADDEQ: case P_SUBEQ: case P_MULEQ: case P_DIVEQ: case P_MODEQ: case P_ANDEQ:
        case P_OREQ: case P_XOREQ: case P_SHLEQ: case P_SHREQ: case P_INC: case P_DEC: return 1;
        default: return 0;
    }
}
/* Whether the body writes nothing but plain names that are not globals and
   calls nothing: then an argument read later reads the same value */
static int quiet_body_at(int from, int depth);
static int body_writes_locals_only(int from) { return quiet_body_at(from, 0); }
static int quiet_body_at(int from, int depth) {
    int braces = 0;
    for (int i = from; braces || !is_p_at(i, '}'); ++i) {  /* inner braces: a struct type only */
        Tok* k = &g_toks[i];
        if (is_p_at(i, '{')) { ++braces; continue; }
        if (is_p_at(i, '}')) { --braces; continue; }
        if (braces) continue;
        if (k->kind == T_ID && !g_idents[k->id].kw && is_p_at(i + 1, '(')) {
            /* a call: fine when to a function that is quiet itself, inlined or not */
            Sym* f = find_sym(k->id);
            if (!f || f->kind != S_FUNC || !f->inl || depth >= 3 || !quiet_body_at(f->inl, depth + 1)) return 0;
            continue;
        }
        if (!is_assign_tok(k)) continue;
        int id = -1;
        if (g_toks[i - 1].kind == T_ID) id = i - 1;
        else if ((k->id == P_INC || k->id == P_DEC) && g_toks[i + 1].kind == T_ID) id = i + 1;
        if (id < 0) return 0;
        /* name.member = ...: the name's own storage */
        while (is_p_at(id - 1, '.') && g_toks[id - 2].kind == T_ID) id -= 2;
        Tok* before = &g_toks[id - 1];
        if (before->kind == T_P && (before->id == '.' || before->id == P_ARROW || before->id == '*' || before->id == ']')) return 0;
        Sym* v = find_sym(g_toks[id].id);
        if (v && v->kind == S_VAR && !v->local && !g_idents[g_toks[id].id].kw) return 0;   /* a global */
    }
    return 1;
}
/* How the parameter `name` is used in the body: how often it is read, or
   -1 when it is written, has its address taken or names a member */
static int param_reads(int from, int name) {
    int uses = 0, braces = 0;
    for (int i = from; braces || !is_p_at(i, '}'); ++i) {    /* inner braces: a struct type only */
        if (is_p_at(i, '{')) ++braces;
        if (is_p_at(i, '}')) --braces;
        if (g_toks[i].kind != T_ID || g_toks[i].id != name) continue;
        if (is_assign_tok(&g_toks[i + 1]) || is_p_at(i - 1, P_INC) || is_p_at(i - 1, P_DEC) || is_p_at(i - 1, '&')) return -1;
        if (is_p_at(i - 1, '.') || is_p_at(i - 1, P_ARROW)) return -1;
        ++uses;
    }
    return uses;
}
/* An argument read again at each use costs nothing: a variable or a constant */
static int cheap_arg(Node* a) {
    if (a->kind == N_CAST && a->a->kind == N_NUM) a = a->a;
    return a->kind == N_NUM || (a->kind == N_VAR && a->var->kind == S_VAR && a->ty->kind != TY_ARRAY);
}
/* The rest of an inlined body as one expression: declarations and
   statements in a comma sequence; `if (c) return x;` makes the rest the
   other branch of c ? x : rest */
static Node* inline_rest(Type* ret, Tok* t) {
    Node* seq = 0;
    for (;;) {
        if (g_inline_fail) return 0;
        if (consume_kw(KW_RETURN)) {
            Node* r = conv(expr(), ret);
            expect(';');
            return seq ? comma(seq, r, t) : r;
        }
        if (consume_kw(KW_IF)) {
            expect('('); Node* c = expr(); expect(')');
            check_scalar(c);
            Node* n = new_node(N_COND, t); n->c = c;
            if (consume_kw(KW_RETURN)) {
                n->a = conv(expr(), ret);
                expect(';');
                n->b = inline_rest(ret, t);
                if (!n->b) return 0;
                n->ty = ret;
                return seq ? comma(seq, n, t) : n;
            }
            Node* e = expr();
            expect(';');
            n->a = comma(e, new_num(0, t), t); n->b = new_num(0, t); n->ty = ty_int;
            seq = seq ? comma(seq, n, t) : n;
            continue;
        }
        if (is_typename_tok(cur())) {
            Attr at = {0, 0, 0};
            Type* base = declspec(&at);
            for (;;) {
                Type* ty = declarator(base);
                int name = g_dname;
                if (!name || ty->kind == TY_FUNC || ty->size <= 0) { g_inline_fail = 1; return 0; }
                const int init = consume('=');
                if (init && (ty->kind == TY_ARRAY || ty->kind == TY_STRUCT)) { g_inline_fail = 1; return 0; }
                Node* iv = init ? assign_expr() : 0;
                Sym* v = new_sym(S_VAR, name, ty); v->local = 1; v->offset = alloc_local(ty); v->tok = t;
                ra_new_local(v);
                scope_push_sym(v);
                if (iv) {
                    Node* var = new_node(N_VAR, t); var->var = v; var->ty = ty;
                    Node* as = new_assign(var, iv, t);
                    seq = seq ? comma(seq, as, t) : as;
                }
                if (!consume(',')) break;
            }
            expect(';');
            continue;
        }
        Node* e = expr();
        expect(';');
        seq = seq ? comma(seq, e, t) : e;
    }
}
static Node* inline_call(Sym* f, Type* ft, Node* args, Tok* t) {
    const int save_tp = tp, save_floor = g_inline_floor, save_fail = g_inline_fail, save_unit = g_inline_unit;
    g_inline_floor = g_nsyms;
    g_inline_fail = 0;
    g_inline_unit = f->unit;
    ++g_inline_depth;
    enter_scope();
    Node* seq = 0;
    Type* p = ft->params;
    const int quiet_body = body_writes_locals_only(f->inl);
    for (Node* a = args; a; a = a->next, p = p->next) {
        const int reads = quiet_body && pure_expr(a) ? param_reads(f->inl, p->name) : -1;
        if (reads == 0 || reads == 1 || (reads > 1 && cheap_arg(a))) {
            Sym* v = new_sym(S_VAR, p->name, p); v->tok = t; v->alias = a;   /* read where it is used */
            scope_push_sym(v);
            continue;
        }
        Sym* v = new_sym(S_VAR, p->name, p); v->local = 1; v->offset = alloc_local(p); v->tok = t;
        ra_new_local(v);
        scope_push_sym(v);
        Node* var = new_node(N_VAR, t); var->var = v; var->ty = p;
        Node* as = new_node(N_ASSIGN, t); as->a = var; as->b = a; as->ty = p;
        seq = seq ? comma(seq, as, t) : as;
    }
    tp = f->inl;
    Node* r = inline_rest(ft->ret, t);
    if (r && seq) r = comma(seq, r, t);
    leave_scope();
    --g_inline_depth;
    tp = save_tp;
    const int failed = g_inline_fail || !r;
    g_inline_floor = save_floor;
    g_inline_fail = save_fail;
    g_inline_unit = save_unit;
    return failed ? 0 : r;
}

static Node* func_call(Node* fn, Tok* t) {
    Type* ft = fn->ty;
    if (ft->kind == TY_PTR && ft->base->kind == TY_FUNC) ft = ft->base;
    if (ft->kind != TY_FUNC) error_at(t, "called object is not a function");
    Node* n = new_node(N_CALL, t); n->a = fn; n->ty = ft->ret;
    Node head; head.next = 0; Node* last = &head;
    Type* param = ft->params;
    int nargs = 0;
    while (!consume(')')) {
        if (nargs) expect(',');
        Node* a = assign_expr();
        check_value(a);
        if (param) {
            if (param->kind == TY_STRUCT || a->ty->kind == TY_STRUCT) {
                if (param->kind != TY_STRUCT || a->ty->kind != TY_STRUCT || param->size != a->ty->size || param->mem != a->ty->mem)
                    error_at(a->tok, "incompatible struct argument");
            } else {
                a = conv(a, param);
                if (is_integer(param) && is_integer(a->ty) && param->size < 4) a = new_cast(a, param, a->tok);
            }
            param = param->next;
        } else if (!ft->variadic && !ft->oldstyle) {
            error_at(a->tok, "too many arguments in function call");
        } else if (a->ty->kind == TY_FLOAT) {
            a = conv(a, ty_double);                 /* default argument promotion */
        }
        last->next = a; last = a;
        ++nargs;
    }
    if (param) error_at(t, "too few arguments in function call");
    n->b = head.next;
    n->val = nargs;
    if (fn->kind == N_VAR && fn->var->kind == S_FUNC && fn->var->inl && g_in_function && g_inline_depth < 3 &&
        fn->var != g_cur_fn) {
        Node* in = inline_call(fn->var, ft, head.next, t);
        if (in) return in;
    }
    if (n->ty->kind == TY_STRUCT) {                 /* the result goes to a temporary of the caller */
        if (!g_in_function) error_at(t, "function call outside a function");
        n->off = alloc_local(n->ty);
    }
    return n;
}

static Node* primary(void) {
    Tok* t = cur();
    if (consume('(')) {
        if (is_p('{')) error_at(t, "statement expressions are not supported");
        Node* e = expr();
        expect(')');
        return e;
    }
    if (t->kind == T_NUM) {
        ++tp;
        if (t->fp) return new_fnum(t->fv, t->fp == 1 ? ty_float : ty_double, t);
        if (t->ll) return new_llnum((long long)t->u64, t->uns ? ty_ullong : ty_llong, t);
        Node* n = new_num(t->val, t);
        if (t->uns) n->ty = ty_uint;
        return n;
    }
    if (t->kind == T_STR) return string_literal();
    if (t->kind == T_ID) {
        int k = g_idents[t->id].kw;
        if (k == KW_VA_START) {
            ++tp; expect('(');
            Node* ap = assign_expr(); expect(',');
            Node* last = assign_expr(); expect(')');
            Node* addr = new_node(N_ADDR, t); addr->a = last; addr->ty = pointer_to(last->ty);
            int step = align_to(last->ty->size < 4 ? 4 : last->ty->size, 4);
            Node* p = new_add(new_cast(addr, pointer_to(ty_char), t), new_num(step, t), t);
            return new_assign(ap, p, t);
        }
        if (k == KW_VA_ARG) {
            ++tp; expect('(');
            Node* ap = assign_expr(); expect(',');
            Type* ty = type_name(); expect(')');
            int size = align_to(ty->size < 4 ? 4 : ty->size, 4);
            Node* step = new_assign(ap, new_add(ap, new_num(size, t), t), t);
            Node* at = new_cast(new_sub(ap, new_num(size, t), t), pointer_to(ty), t);
            Node* val = new_deref(at, t);
            Node* n = new_node(N_COMMA, t); n->a = step; n->b = val; n->ty = ty;
            return n;
        }
        if (k == KW_VA_END) { ++tp; expect('('); assign_expr(); expect(')'); Node* z = new_num(0, t); z->ty = ty_void; return z; }
        if (k == KW_EXIT) {
            ++tp; expect('(');
            Node* code = assign_expr(); expect(')');
            Node* n = new_node(N_EXIT, t); n->a = code; n->ty = ty_void;
            return n;
        }
        if (k >= KW_B_FIRST && k < KW_B_LAST) {
            ++tp; expect('(');
            Node* n = new_node(N_BUILTIN, t); n->val = k;
            Node* x = assign_expr(); check_scalar(x);
            switch (k) {
                case KW_B_SQRTF: case KW_B_FABSF: n->a = conv(x, ty_float); n->ty = ty_float; break;
                case KW_B_ATAN2: {
                    expect(','); Node* y = assign_expr(); check_scalar(y);
                    n->a = conv(x, ty_double); n->b = conv(y, ty_double); n->ty = ty_double; break;
                }
                case KW_B_UDIV64: case KW_B_UMOD64: {
                    expect(','); Node* d = assign_expr(); check_scalar(d);
                    n->a = conv(x, ty_ullong); n->b = conv(d, ty_uint); n->ty = ty_uint; break;
                }
                case KW_B_SYSCALL: {
                    Node* list = conv(x, ty_uint); Node* last = list;
                    for (int i = 0; i < 3; ++i) {
                        expect(','); Node* a = assign_expr(); check_scalar(a);
                        last->next = conv(a, ty_uint); last = last->next;
                    }
                    n->a = list; n->ty = ty_int; break;
                }
                default: n->a = conv(x, ty_double); n->ty = ty_double; break;
            }
            expect(')');
            return n;
        }
        if (k == KW_SIZEOF) error_at(t, "internal: sizeof");
        if (k) error_id(t, "unexpected keyword '", t->id, "'");
        ++tp;
        Sym* s = find_sym(t->id);
        if (!s) {
            if (is_p('(')) error_id(t, "implicit declaration of function '", t->id, "' (declare or define it before use)");
            error_id(t, "'", t->id, "' undeclared");
        }
        if (s->kind == S_ENUM) return new_num(s->val, t);
        if (s->kind == S_TYPEDEF) error_id(t, "unexpected type name '", t->id, "'");
        if (s->alias) {                 /* a copy: the argument may be read again, and a call links its args by next */
            Node* c = new_node(N_NUM, t);
            *c = *(Node*)s->alias;
            c->next = 0;
            return c;
        }
        if (g_inline_depth && s->local && (int)(s - g_syms) < g_inline_floor)
            g_inline_fail = 1;                      /* a caller's local hides a name of the inlined body */
        if (g_inline_depth && !s->local && s->kind == S_VAR && s->is_static && s->unit != g_inline_unit)
            g_inline_fail = 1;                      /* a file's static variable seen from another file */
        Node* n = new_node(N_VAR, t); n->var = s; n->ty = s->ty;
        return n;
    }
    error_at(t, "expression expected");
    return 0;
}

/* An unnamed local of the current function */
static Node* new_temp(Type* ty, Tok* t) {
    if (!g_in_function) error_at(t, "this expression is only allowed inside a function");
    Sym* s = new_sym(S_VAR, 0, ty); s->local = 1; s->offset = alloc_local(ty); s->tok = t;
    ra_new_local(s);
    Node* v = new_node(N_VAR, t); v->var = s; v->ty = ty;
    return v;
}
static Node* comma(Node* a, Node* b, Tok* t) { Node* c = new_node(N_COMMA, t); c->a = a; c->b = b; c->ty = b->ty; return c; }

/* `lhs op= rhs` on long long or floating values: p = &lhs, *p = *p op rhs */
static int addr_ecx(Node* n, int emit);
static Node* lower_opassign(Node* lhs, Node* rhs, int op, Tok* t) {
    if (addr_mode(lhs).mode != AM_NONE || addr_ecx(lhs, 0)) {   /* no side effects: lhs = lhs op rhs */
        Node* val = new_binary(op, lhs, rhs, t);
        if (op == N_ADD || op == N_SUB || op == N_MUL || op == N_AND || op == N_OR || op == N_XOR) val = fold(val);
        return new_assign(lhs, val, t);
    }
    Node* p = new_temp(pointer_to(lhs->ty), t);
    Node* addr = new_node(N_ADDR, t); addr->a = lhs; addr->ty = p->ty;
    Node* val = new_binary(op, new_deref(p, t), rhs, t);
    if (op == N_ADD || op == N_SUB || op == N_MUL || op == N_AND || op == N_OR || op == N_XOR) val = fold(val);
    return comma(new_assign(p, addr, t), new_assign(new_deref(p, t), val, t), t);
}
/* ++/-- on long long or floating values */
static Node* lower_inc(Node* e, int d, int post, Tok* t) {
    if (!post) return lower_opassign(e, new_num(1, t), d > 0 ? N_ADD : N_SUB, t);
    Node* p = new_temp(pointer_to(e->ty), t);
    Node* old = new_temp(e->ty, t);
    Node* addr = new_node(N_ADDR, t); addr->a = e; addr->ty = p->ty;
    Node* c = comma(new_assign(p, addr, t), new_assign(old, new_deref(p, t), t), t);
    c = comma(c, new_assign(new_deref(p, t), new_binary(d > 0 ? N_ADD : N_SUB, old, new_num(1, t), t), t), t);
    return comma(c, old, t);
}

static Node* postfix(void) {
    Node* n = primary();
    for (;;) {
        Tok* t = cur();
        if (consume('[')) {
            Node* idx = expr();
            expect(']');
            n = new_deref(new_add(n, idx, t), t);
            continue;
        }
        if (consume('(')) { n = func_call(n, t); continue; }
        if (consume('.')) { n = member_access(n, t); continue; }
        if (consume(P_ARROW)) { n = member_access(new_deref(n, t), t); continue; }
        if (is_p(P_INC) || is_p(P_DEC)) {
            int d = is_p(P_INC) ? 1 : -1; ++tp;
            check_lvalue(n, t);
            check_scalar(n);
            if (vclass(n->ty) == VC_LL || vclass(n->ty) == VC_FP) { n = lower_inc(n, d, 1, t); continue; }
            Node* x = new_node(N_INC, t); x->a = n; x->ty = n->ty; x->off = 1;
            x->val = d * ((n->ty->kind == TY_PTR) ? (n->ty->base->kind == TY_VOID ? 1 : n->ty->base->size) : 1);
            n = x;
            continue;
        }
        return n;
    }
}

static int is_type_start(int i) {
    return is_p_at(i, '(') && is_typename_tok(&g_toks[i + 1]);
}

static Node* unary(void) {
    Tok* t = cur();
    if (consume('+')) { Node* e = cast_expr(); check_scalar(e); return e; }
    if (consume('-')) {
        Node* e = cast_expr(); check_scalar(e);
        if (e->kind == N_NUM) {
            if (vclass(e->ty) == VC_FP) return new_fnum(-e->fv, e->ty, t);
            if (vclass(e->ty) == VC_LL) return new_llnum((long long)(0ull - (unsigned long long)e->llv), e->ty, t);
            Node* r = new_num(-e->val, t); r->ty = e->ty; return r;
        }
        Node* n = new_node(N_NEG, t); n->ty = arith_type(value_type(e->ty), ty_int); n->a = conv(e, n->ty); return n;
    }
    if (consume('!')) {
        Node* e = cast_expr(); check_scalar(e);
        if (e->kind == N_NUM) return new_num(vclass(e->ty) == VC_FP ? e->fv == 0.0 : vclass(e->ty) == VC_LL ? e->llv == 0 : !e->val, t);
        Node* n = new_node(N_NOT, t); n->a = e; n->ty = ty_int; return n;
    }
    if (consume('~')) {
        Node* e = cast_expr(); check_scalar(e);
        if (is_flt(e->ty)) error_at(t, "'~' on a floating value");
        if (e->kind == N_NUM) {
            if (vclass(e->ty) == VC_LL) return new_llnum(~e->llv, e->ty, t);
            Node* r = new_num(~e->val, t); r->ty = e->ty; return r;
        }
        Node* n = new_node(N_BNOT, t); n->ty = arith_type(value_type(e->ty), ty_int); n->a = conv(e, n->ty); return n;
    }
    if (consume('*')) return new_deref(cast_expr(), t);
    if (consume('&')) {
        Node* e = cast_expr();
        if (e->kind == N_VAR && e->var->kind == S_FUNC) { Node* n = new_node(N_ADDR, t); n->a = e; n->ty = pointer_to(e->ty); return n; }
        if (!is_lvalue(e) && e->kind != N_STR) error_at(t, "cannot take the address of this");
        Node* n = new_node(N_ADDR, t); n->a = e; n->ty = pointer_to(e->ty);
        return n;
    }
    if (is_p(P_INC) || is_p(P_DEC)) {
        int d = is_p(P_INC) ? 1 : -1; ++tp;
        Node* e = unary();
        check_lvalue(e, t); check_scalar(e);
        if (vclass(e->ty) == VC_LL || vclass(e->ty) == VC_FP) return lower_inc(e, d, 0, t);
        Node* x = new_node(N_INC, t); x->a = e; x->ty = e->ty; x->off = 0;
        x->val = d * ((e->ty->kind == TY_PTR) ? (e->ty->base->kind == TY_VOID ? 1 : e->ty->base->size) : 1);
        return x;
    }
    if (consume_kw(KW_SIZEOF)) {
        Type* ty;
        if (is_type_start(tp)) { ++tp; ty = type_name(); expect(')'); }
        else {
            int saved_nodes = g_nnodes;
            Node* e = unary();
            ty = e->ty;
            g_nnodes = saved_nodes;
        }
        if (ty->kind == TY_ARRAY && ty->len < 0) error_at(t, "sizeof an array of unknown size");
        if (ty->kind == TY_STRUCT && !ty->complete) error_at(t, "sizeof an incomplete struct");
        if (ty->kind == TY_VOID || ty->kind == TY_FUNC) { Node* r = new_num(1, t); r->ty = ty_uint; return r; }
        Node* r = new_num(ty->size, t); r->ty = ty_uint;
        return r;
    }
    return postfix();
}

static Node* cast_expr(void) {
    Tok* t = cur();
    if (is_type_start(tp)) {
        int save = tp;
        ++tp;
        Type* ty = type_name();
        expect(')');
        if (is_p('{')) { tp = save; error_at(t, "compound literals are not supported"); }
        Node* e = cast_expr();
        if (ty->kind == TY_STRUCT) error_at(t, "cannot cast to a struct");
        if (ty->kind != TY_VOID) check_scalar(e);
        if (ty->kind == TY_PTR && is_flt(value_type(e->ty))) error_at(t, "cannot cast a floating value to a pointer");
        if (is_flt(ty) && value_type(e->ty)->kind == TY_PTR) error_at(t, "cannot cast a pointer to a floating type");
        if (e->kind == N_NUM && is_arith(ty)) return cast_const(e, ty, t);
        Node* c = new_cast(e, ty, t);
        c->val = 1;                                 /* explicit: drops extra precision */
        return c;
    }
    return unary();
}

static Node* mul_expr(void) {
    Node* n = cast_expr();
    for (;;) {
        Tok* t = cur();
        if (consume('*')) n = fold(new_binary(N_MUL, n, cast_expr(), t));
        else if (consume('/')) n = fold(new_binary(N_DIV, n, cast_expr(), t));
        else if (consume('%')) n = fold(new_binary(N_MOD, n, cast_expr(), t));
        else return n;
    }
}
static Node* add_expr(void) {
    Node* n = mul_expr();
    for (;;) {
        Tok* t = cur();
        if (consume('+')) n = new_add(n, mul_expr(), t);
        else if (consume('-')) n = new_sub(n, mul_expr(), t);
        else return n;
    }
}
static Node* shift_expr(void) {
    Node* n = add_expr();
    for (;;) {
        Tok* t = cur();
        if (consume(P_SHL)) n = fold(new_binary(N_SHL, n, add_expr(), t));
        else if (consume(P_SHR)) n = fold(new_binary(N_SHR, n, add_expr(), t));
        else return n;
    }
}
static Node* rel_expr(void) {
    Node* n = shift_expr();
    for (;;) {
        Tok* t = cur();
        if (consume('<')) n = fold(new_binary(N_LT, n, shift_expr(), t));
        else if (consume(P_LE)) n = fold(new_binary(N_LE, n, shift_expr(), t));
        else if (consume('>')) { Node* r = shift_expr(); n = fold(new_binary(N_LT, r, n, t)); }
        else if (consume(P_GE)) { Node* r = shift_expr(); n = fold(new_binary(N_LE, r, n, t)); }
        else return n;
    }
}
static Node* eq_expr(void) {
    Node* n = rel_expr();
    for (;;) {
        Tok* t = cur();
        if (consume(P_EQ)) n = fold(new_binary(N_EQ, n, rel_expr(), t));
        else if (consume(P_NE)) n = fold(new_binary(N_NE, n, rel_expr(), t));
        else return n;
    }
}
static Node* band_expr(void) { Node* n = eq_expr(); for (;;) { Tok* t = cur(); if (consume('&')) n = fold(new_binary(N_AND, n, eq_expr(), t)); else return n; } }
static Node* xor_expr(void) { Node* n = band_expr(); for (;;) { Tok* t = cur(); if (consume('^')) n = fold(new_binary(N_XOR, n, band_expr(), t)); else return n; } }
static Node* bor_expr(void) { Node* n = xor_expr(); for (;;) { Tok* t = cur(); if (consume('|')) n = fold(new_binary(N_OR, n, xor_expr(), t)); else return n; } }
static Node* land_expr(void) {
    Node* n = bor_expr();
    for (;;) {
        Tok* t = cur();
        if (!consume(P_LAND)) return n;
        Node* r = bor_expr(); check_scalar(n); check_scalar(r);
        Node* x = new_node(N_LOGAND, t); x->a = n; x->b = r; x->ty = ty_int; n = x;
    }
}
static Node* lor_expr(void) {
    Node* n = land_expr();
    for (;;) {
        Tok* t = cur();
        if (!consume(P_LOR)) return n;
        Node* r = land_expr(); check_scalar(n); check_scalar(r);
        Node* x = new_node(N_LOGOR, t); x->a = n; x->b = r; x->ty = ty_int; n = x;
    }
}
static Node* cond_expr(void) {
    Node* c = lor_expr();
    Tok* t = cur();
    if (!consume('?')) return c;
    check_scalar(c);
    Node* a = expr();
    expect(':');
    Node* b = cond_expr();
    Node* n = new_node(N_COND, t); n->c = c; n->a = a; n->b = b;
    Type* ta = value_type(a->ty); Type* tb = value_type(b->ty);
    if (is_arith(ta) && is_arith(tb)) { n->ty = arith_type(ta, tb); n->a = conv(a, n->ty); n->b = conv(b, n->ty); }
    else if (ta->kind == TY_PTR) n->ty = ta;
    else if (tb->kind == TY_PTR) n->ty = tb;
    else n->ty = a->ty;
    return n;
}

static Node* assign_expr(void) {
    Node* n = cond_expr();
    Tok* t = cur();
    if (consume('=')) return new_assign(n, assign_expr(), t);
    int op = 0;
    switch (t->kind == T_P ? t->id : 0) {
        case P_ADDEQ: op = N_ADD; break; case P_SUBEQ: op = N_SUB; break;
        case P_MULEQ: op = N_MUL; break; case P_DIVEQ: op = N_DIV; break;
        case P_MODEQ: op = N_MOD; break; case P_ANDEQ: op = N_AND; break;
        case P_OREQ: op = N_OR; break; case P_XOREQ: op = N_XOR; break;
        case P_SHLEQ: op = N_SHL; break; case P_SHREQ: op = N_SHR; break;
    }
    if (!op) return n;
    ++tp;
    Node* r = assign_expr();
    check_lvalue(n, t); check_scalar(n); check_scalar(r);
    if (n->ty->kind != TY_PTR && (vclass(n->ty) != VC_INT || vclass(value_type(r->ty)) != VC_INT))
        return lower_opassign(n, r, op, t);
    if (n->ty->kind == TY_PTR && vclass(value_type(r->ty)) == VC_LL) r = conv(r, ty_int);
    Node* x = new_node(N_OPASSIGN, t); x->a = n; x->ty = n->ty; x->val = op;
    if (n->ty->kind == TY_PTR) {
        if (op != N_ADD && op != N_SUB) error_at(t, "invalid operator on a pointer");
        int sz = n->ty->base->kind == TY_VOID ? 1 : n->ty->base->size;
        x->b = sz == 1 ? r : fold(new_binary(N_MUL, r, new_num(sz, t), t));
        x->uns = 0;
    } else {
        if (value_type(r->ty)->kind == TY_PTR) error_at(t, "invalid operands");
        x->b = r;
        Type* at = arith_type(value_type(n->ty), value_type(r->ty));
        x->uns = (op == N_SHR || op == N_SHL) ? n->ty->uns : at->uns;
    }
    return x;
}

static Node* expr(void) {
    Node* n = assign_expr();
    while (is_p(',')) {
        Tok* t = cur(); ++tp;
        Node* r = assign_expr();
        Node* c = new_node(N_COMMA, t); c->a = n; c->b = r; c->ty = r->ty; n = c;
    }
    return n;
}

static int const_expr(void) {
    int saved = g_nnodes;
    Node* n = cond_expr();
    int v = eval_rel(n, 0);
    g_nnodes = saved;
    return v;
}

/* ------------------------------------------------------------------ */
/* Initializers                                                        */
/* ------------------------------------------------------------------ */
typedef struct Init { Type* ty; Node* expr; struct Init* kid; struct Init* next; int nkids; } Init;
static Init g_inits[MAX_INITS];
static int g_ninits;
static Init* new_init(Type* ty) {
    if (g_ninits >= MAX_INITS) error_at(cur(), "initializer too large");
    Init* in = &g_inits[g_ninits++];
    k_memset(in, 0, sizeof(*in)); in->ty = ty;
    return in;
}
static void init_add_kid(Init* p, Init* k, Init** last) {
    if (*last) (*last)->next = k; else p->kid = k;
    *last = k; ++p->nkids;
}
static int is_init_end(void) { return is_p('}') || (is_p(',') && is_p_at(tp + 1, '}')); }
static void consume_init_end(void) { if (consume(',')) ; expect('}'); }

static Init* initializer2(Type* ty);

static Init* string_init(Type* ty) {
    Tok* t = cur();
    /* concatenate adjacent literals */
    int total = 0, i = tp;
    while (g_toks[i].kind == T_STR) total += g_toks[i++].len;
    char* s = str_alloc(total + 1);
    int o = 0;
    while (cur()->kind == T_STR) { k_memcpy(s + o, cur()->str, cur()->len); o += cur()->len; ++tp; }
    s[o] = 0;
    int len = ty->len < 0 ? total + 1 : ty->len;
    if (ty->len >= 0 && total > ty->len) warn_at(t, "initializer string is longer than the array");
    Init* in = new_init(ty->len < 0 ? array_of(ty->base, len) : ty);
    Init* last = 0;
    for (int k = 0; k < len && k <= total; ++k) {
        Init* c = new_init(ty->base);
        c->expr = new_num(k < total ? (int)(signed char)s[k] : 0, t);
        init_add_kid(in, c, &last);
    }
    return in;
}

static Init* array_init(Type* ty, int braced) {
    Init* in = new_init(ty);
    Init* last = 0;
    int i = 0;
    if (braced) {
        while (!is_init_end()) {
            if (i > 0) expect(',');
            if (is_p('[') || is_p('.')) error_at(cur(), "designated initializers are not supported");
            if (ty->len >= 0 && i >= ty->len) {
                warn_at(cur(), "excess elements in array initializer");
                initializer2(ty->base); ++i; continue;
            }
            init_add_kid(in, initializer2(ty->base), &last);
            ++i;
        }
        consume_init_end();
    } else {
        if (ty->len < 0) error_at(cur(), "missing braces in initializer");
        while (i < ty->len && !is_init_end()) {
            if (i > 0) expect(',');
            init_add_kid(in, initializer2(ty->base), &last);
            ++i;
        }
    }
    if (ty->len < 0) in->ty = array_of(ty->base, i);
    return in;
}

static Init* struct_init(Type* ty, int braced) {
    Init* in = new_init(ty);
    Init* last = 0;
    Member* m = ty->mem;
    int i = 0;
    if (braced) {
        while (!is_init_end()) {
            if (i > 0) expect(',');
            if (is_p('[') || is_p('.')) error_at(cur(), "designated initializers are not supported");
            if (!m) { warn_at(cur(), "excess elements in struct initializer"); initializer2(ty_int); ++i; continue; }
            init_add_kid(in, initializer2(m->ty), &last);
            m = ty->is_union ? 0 : m->next;
            ++i;
        }
        consume_init_end();
    } else {
        while (m && !is_init_end()) {
            if (i > 0) expect(',');
            init_add_kid(in, initializer2(m->ty), &last);
            m = ty->is_union ? 0 : m->next;
            ++i;
        }
    }
    return in;
}

static Init* initializer2(Type* ty) {
    if (ty->kind == TY_ARRAY && (ty->base->kind == TY_CHAR)) {
        if (cur()->kind == T_STR) return string_init(ty);
        if (is_p('{') && g_toks[tp + 1].kind == T_STR) {
            ++tp; Init* in = string_init(ty); consume_init_end(); return in;
        }
    }
    if (ty->kind == TY_ARRAY) {
        if (consume('{')) return array_init(ty, 1);
        return array_init(ty, 0);
    }
    if (ty->kind == TY_STRUCT) {
        if (!ty->complete) error_at(cur(), "initializing an incomplete struct");
        if (consume('{')) return struct_init(ty, 1);
        int save = tp, saved_nodes = g_nnodes;
        Node* e = assign_expr();
        if (e->ty->kind == TY_STRUCT) { Init* in = new_init(ty); in->expr = e; return in; }
        tp = save; g_nnodes = saved_nodes;
        return struct_init(ty, 0);
    }
    Init* in = new_init(ty);
    if (consume('{')) { in->expr = assign_expr(); consume_init_end(); }
    else in->expr = assign_expr();
    check_value(in->expr);
    if (is_arith(ty)) { check_scalar(in->expr); in->expr = conv(in->expr, ty); }
    return in;
}

/* Writes a global initializer into the data section. */
static void write_global_init(Init* in, int off) {
    Type* ty = in->ty;
    if (in->expr) {
        if (ty->kind == TY_STRUCT) error_at(in->expr->tok, "initializer element is not constant");
        if (is_flt(ty)) {
            double v = eval_fp(in->expr);
            if (ty->kind == TY_FLOAT) { float f = (float)v; k_memcpy(g_data + off, &f, 4); }
            else k_memcpy(g_data + off, &v, 8);
            return;
        }
        if (ty->kind == TY_LLONG) {
            long long v = eval_ll(in->expr);
            k_memcpy(g_data + off, &v, 8);
            return;
        }
        Rel r = {0, 0, 0};
        int v = eval_rel(in->expr, &r);
        if (r.sym || r.has_str) {
            if (ty->size != 4) error_at(in->expr->tok, "an address does not fit in this type");
            add_fix(SEC_DATA, F_ABS, off, r.sym, r.sym ? 0 : SEC_DATA, r.sym ? v : r.str_off + v);
            return;
        }
        if (ty->size == 1) g_data[off] = (u8)v;
        else if (ty->size == 2) { g_data[off] = (u8)v; g_data[off + 1] = (u8)(v >> 8); }
        else put32(g_data + off, (u32)v);
        return;
    }
    int i = 0;
    Member* m = ty->mem;
    for (Init* k = in->kid; k; k = k->next, ++i) {
        if (ty->kind == TY_ARRAY) write_global_init(k, off + i * ty->base->size);
        else { write_global_init(k, off + m->offset); m = m->next; }
    }
}

/* ------------------------------------------------------------------ */
/* Statements and functions                                            */
/* ------------------------------------------------------------------ */
static int g_frame;                         /* bytes of locals (grows down) */
static Type* g_fn_ret;
static int g_brk[4096], g_nbrk;
static int g_cont[4096], g_ncont;
typedef struct { int val; int pos; int is_default; } Case;
static Case g_cases[4096];
static int g_ncases;
static int g_in_switch;
typedef struct { int name; int pos; Tok* tok; } Label;
static Label g_labels[512], g_gotos[1024];
static int g_nlabels, g_ngotos;
static int g_static_counter;

static int alloc_local(Type* ty) {
    int a = ty->align < 1 ? 1 : ty->align;
    if (a < 4 && ty->size >= 4) a = 4;
    g_frame = align_to(g_frame + ty->size, a);
    return -g_frame;
}

static void store_local(Type* ty, int off) {
    switch (ty->kind) {
        case TY_CHAR: e2(0x88, 0x85); break;
        case TY_SHORT: e3(0x66, 0x89, 0x85); break;
        case TY_FLOAT: e2(0xD9, 0x9D); break;           /* fstp dword [ebp+off] */
        case TY_DOUBLE: e2(0xDD, 0x9D); break;          /* fstp qword [ebp+off] */
        case TY_LLONG:
            e2(0x89, 0x85); e4((u32)off);               /* mov [ebp+off],eax */
            e2(0x89, 0x95); e4((u32)(off + 4));         /* mov [ebp+off+4],edx */
            return;
        default: e2(0x89, 0x85); break;
    }
    e4((u32)off);
}

static void gen_local_init(Init* in, int off) {
    Type* ty = in->ty;
    if (in->expr) {
        gen_expr(in->expr);
        if (ty->kind == TY_STRUCT) {
            e1(0x56); e1(0x57);                   /* push esi; push edi */
            e2(0x89, 0xC6);                       /* mov esi, eax */
            e2(0x8D, 0xBD); e4((u32)off);         /* lea edi, [ebp+off] */
            e1(0xB9); e4((u32)ty->size);
            e2(0xF3, 0xA4);
            e1(0x5F); e1(0x5E);
        } else store_local(ty, off);
        return;
    }
    int i = 0;
    Member* m = ty->mem;
    for (Init* k = in->kid; k; k = k->next, ++i) {
        if (ty->kind == TY_ARRAY) gen_local_init(k, off + i * ty->base->size);
        else { gen_local_init(k, off + m->offset); m = m->next; }
    }
}

static void zero_local(int off, int size) {
    e1(0x57);                                     /* push edi */
    e2(0x8D, 0xBD); e4((u32)off);                 /* lea edi, [ebp+off] */
    e2(0x31, 0xC0);                               /* xor eax, eax */
    e1(0xB9); e4((u32)size);                      /* mov ecx, size */
    e2(0xF3, 0xAA);                               /* rep stosb */
    e1(0x5F);
}

static void stmt(void);
static void compound_stmt(void);

/* The registers the function keeps locals in, saved in its frame */
static int g_ra_nsave;
static u8 g_ra_save_reg[3];
static int g_ra_save_off[3];
static void gen_epilogue(void) {
    for (int i = 0; i < g_ra_nsave; ++i) { e2(0x8B, (u8)(0x85 | g_ra_save_reg[i] << 3)); e4((u32)g_ra_save_off[i]); }
    e2(0x89, 0xEC); e1(0x5D); e1(0xC3);         /* mov esp,ebp; pop ebp; ret */
}

/* What a function returns when it ends without a value */
static void gen_default_return(void) {
    switch (vclass(g_fn_ret)) {
        case VC_FP: e2(0xD9, 0xEE); return;                       /* fldz */
        case VC_LL: e2(0x31, 0xC0); e2(0x31, 0xD2); return;
        case VC_ADDR: e3(0x8B, 0x45, 0x08); return;              /* mov eax,[ebp+8] */
        default: e2(0x31, 0xC0); return;
    }
}

/* Declares a global (or static) variable; returns its symbol. */
static Sym* declare_global_var(Type* ty, Attr* a, Tok* nt, int name) {
    Sym* s = find_sym(name);
    if (private_to_other_unit(s, a->is_static) && (s->kind == S_VAR || s->kind == S_FUNC)) s = 0;
    if (s && s->kind == S_VAR && !s->local && in_current_scope(s)) {
        if (s->ty->kind == TY_ARRAY && s->ty->len < 0 && ty->kind == TY_ARRAY) s->ty = ty;
        return s;
    }
    if (s && in_current_scope(s) && s->kind != S_VAR) error_id(nt, "'", name, "' redeclared as a different kind of symbol");
    s = new_sym(S_VAR, name, ty);
    s->tok = nt;
    s->is_static = a->is_static;
    s->unit = g_unit;
    scope_push_sym(s);
    g_globals[g_nglobals++] = s;
    return s;
}

static void global_initializer(Sym* s) {
    Init* in = initializer2(s->ty);
    if (s->ty->kind == TY_ARRAY && s->ty->len < 0) s->ty = in->ty;
    if (s->sec == SEC_DATA) error_id(s->tok, "redefinition of '", s->name, "'");
    if (s->ty->kind == TY_STRUCT && !s->ty->complete) error_at(s->tok, "variable has incomplete type");
    s->sec = SEC_DATA;
    s->offset = data_alloc(s->ty->size, s->ty->align);
    write_global_init(in, s->offset);
    s->defined = 1;
}

static void local_declaration(void) {
    Attr a = {0, 0, 0};
    Type* base = declspec(&a);
    int first = 1;
    while (!consume(';')) {
        if (!first) { if (!is_p(',')) expect_semi(); expect(','); }
        first = 0;
        Type* ty = declarator(base);
        Tok* nt = g_dtok;
        int name = g_dname;
        if (!name) error_at(cur(), "variable name expected");
        if (a.is_typedef) {
            Sym* s = new_sym(S_TYPEDEF, name, ty); s->tok = nt; scope_push_sym(s);
            continue;
        }
        if (ty->kind == TY_FUNC) {
            Sym* s = find_sym(name);
            if (!(s && s->kind == S_FUNC)) {
                s = new_sym(S_FUNC, name, ty); s->tok = nt;
                g_globals[g_nglobals++] = s;
                scope_push_sym(s);
            }
            continue;
        }
        if (ty->kind == TY_VOID) error_at(nt, "variable declared void");
        if (a.is_extern) {
            Sym* s = new_sym(S_VAR, name, ty); s->tok = nt;
            Sym* g = 0;
            for (int i = 0; i < g_nglobals; ++i) if (g_globals[i]->name == name && g_globals[i]->kind == S_VAR && !g_globals[i]->local) g = g_globals[i];
            if (g) { scope_push_sym(g); continue; }
            scope_push_sym(s); g_globals[g_nglobals++] = s;
            continue;
        }
        if (a.is_static) {
            Sym* s = new_sym(S_VAR, name, ty); s->tok = nt;
            scope_push_sym(s); g_globals[g_nglobals++] = s;
            s->val = ++g_static_counter;
            if (consume('=')) global_initializer(s);
            else if (ty->kind == TY_ARRAY && ty->len < 0) error_at(nt, "array size missing");
            continue;
        }
        Sym* s = new_sym(S_VAR, name, ty);
        s->local = 1; s->tok = nt;
        ra_new_local(s);
        if (consume('=')) {
            /* the name is in scope in its own initializer (int n = sizeof n) */
            const int sized = !(ty->kind == TY_ARRAY && ty->len < 0) && !(ty->kind == TY_STRUCT && !ty->complete);
            if (sized) s->offset = alloc_local(ty);
            scope_push_sym(s);
            Init* in = initializer2(ty);
            s->ty = in->ty;
            if (s->ty->kind == TY_STRUCT && !s->ty->complete) error_at(nt, "variable has incomplete type");
            if (!sized) s->offset = alloc_local(s->ty);
            if (s->ty->kind == TY_ARRAY || (s->ty->kind == TY_STRUCT && !in->expr)) zero_local(s->offset, s->ty->size);
            if (!in->expr) ra_bad(s);                       /* int x = { 1 }: kept in memory */
            Node* iv = in->expr && (is_word(s->ty) || s->ty->kind == TY_LLONG) ? conv(in->expr, s->ty) : 0;
            if (iv && iv->kind == N_NUM && vclass(iv->ty) == VC_INT) {          /* a constant straight in */
                if (s->reg) { e1((u8)(0xB8 + s->reg)); e4((u32)iv->val); }     /* mov reg,imm */
                else { Am am = {AM_LOCAL, s, 0}; e1(0xC7); e_am(0, am, 0); e4((u32)iv->val); }   /* mov dword [x],imm */
            } else if (s->reg && in->expr) {
                gen_expr(in->expr);
                e2(0x89, (u8)(0xC0 | s->reg));              /* mov reg,eax */
            } else if (iv) {
                Am am = {AM_LOCAL, s, 0};
                gen_expr(iv);
                store_am(s->ty, am);                        /* eax keeps the value for a load right after */
            } else gen_local_init(in, s->offset);
            ra_use(s);
        } else {
            if (ty->kind == TY_ARRAY && ty->len < 0) error_at(nt, "array size missing");
            if (ty->kind == TY_STRUCT && !ty->complete) error_at(nt, "variable has incomplete type");
            s->offset = alloc_local(ty);
            scope_push_sym(s);
        }
    }
}

static int is_label_start(void) { return cur()->kind == T_ID && !g_idents[cur()->id].kw && is_p_at(tp + 1, ':'); }

/* Jumps when the condition is false; returns the chain to patch */
static int gen_cond_false(Node* n) { check_scalar(n); return gen_jump_if(n, 0, 0); }

/* _Static_assert(expression, "message"); */
static void static_assert_decl(void) {
    Tok* t = cur();
    ++tp; expect('(');
    int v = const_expr();
    expect(',');
    if (cur()->kind != T_STR) error_at(cur(), "string expected in _Static_assert");
    Tok* msg = cur();
    while (cur()->kind == T_STR) ++tp;
    expect(')'); expect_semi();
    if (!v) error3(t, "static assertion failed: ", msg->str, 0);
}

static void patch_list(int* list, int from, int to, int target) {
    for (int i = from; i < to; ++i) patch(list[i], target);
}

static void stmt(void) {
    Tok* t = cur();
    g_cur_tok = t;
    int saved_nodes = g_nnodes;
    if (is_p('{')) { compound_stmt(); return; }
    if (consume(';')) return;
    if (consume_kw(KW_IF)) {
        expect('(');
        Node* c = expr();
        expect(')');
        /* if (c) break; / continue; : one jump to where they go */
        int kw = kw_of(cur());
        if ((kw == KW_BREAK || kw == KW_CONTINUE) && is_p_at(tp + 1, ';') && kw_of(&g_toks[tp + 2]) != KW_ELSE &&
            (kw == KW_BREAK ? g_brk_depth : g_cont_depth)) {
            tp += 2;
            check_scalar(c);
            int chain = gen_jump_if(c, 1, 0);
            g_nnodes = saved_nodes;
            while (chain) {                         /* each jump of the chain joins the list */
                int at = chain - 1;
                chain = (int)get32(g_code + at);
                if (kw == KW_BREAK) g_brk[g_nbrk++] = at; else g_cont[g_ncont++] = at;
            }
            return;
        }
        int fe = gen_cond_false(c);
        g_nnodes = saved_nodes;
        stmt();
        if (consume_kw(KW_ELSE)) {
            int j = jmp_fwd();
            chain_patch(fe, g_clen);
            stmt();
            patch(j, g_clen);
        } else chain_patch(fe, g_clen);
        return;
    }
    if (consume_kw(KW_WHILE)) {
        int top = here();
        expect('('); int fe = gen_cond_false(expr()); expect(')');
        g_nnodes = saved_nodes;
        int b0 = g_nbrk, c0 = g_ncont;
        ++g_brk_depth; ++g_cont_depth;
        stmt();
        --g_brk_depth; --g_cont_depth;
        patch_list(g_cont, c0, g_ncont, top); g_ncont = c0;
        jmp_to(top);
        ra_loop(top, g_clen);
        chain_patch(fe, g_clen);
        patch_list(g_brk, b0, g_nbrk, g_clen); g_nbrk = b0;
        return;
    }
    if (consume_kw(KW_DO)) {
        int top = here();
        int b0 = g_nbrk, c0 = g_ncont;
        ++g_brk_depth; ++g_cont_depth;
        stmt();
        --g_brk_depth; --g_cont_depth;
        if (!consume_kw(KW_WHILE)) error_at(cur(), "expected 'while' after 'do' body");
        patch_list(g_cont, c0, g_ncont, g_clen); g_ncont = c0;
        expect('('); { Node* c = expr(); check_scalar(c); chain_patch(gen_jump_if(c, 1, 0), top); } expect(')'); expect_semi();
        ra_loop(top, g_clen);
        g_nnodes = saved_nodes;
        patch_list(g_brk, b0, g_nbrk, g_clen); g_nbrk = b0;
        return;
    }
    if (consume_kw(KW_FOR)) {
        expect('(');
        enter_scope();
        if (is_typename_tok(cur())) local_declaration();
        else if (!consume(';')) { gen_discard(expr()); expect(';'); }
        g_nnodes = saved_nodes;
        int top = here();
        int fe = 0;
        if (!consume(';')) { fe = gen_cond_false(expr()); expect(';'); }
        g_nnodes = saved_nodes;
        /* the step is parsed now but emitted after the body */
        int step_start = tp;
        int depth = 0, line_break = -1;
        while (!(depth == 0 && is_p(')'))) {
            if (cur()->kind == T_EOF || (depth == 0 && (is_p('{') || is_p(';')))) {
                if (line_break > 0) tp = line_break;   /* most likely where it is missing */
                error_missing("expected ')' after this to close 'for ('", "expected ')' to close 'for ('");
            }
            if (line_break < 0 && depth == 0 && tp > step_start && g_toks[tp - 1].line != cur()->line)
                line_break = tp;
            if (is_p('(')) ++depth;
            if (is_p(')')) --depth;
            ++tp;
        }
        int step_end = tp;
        expect(')');
        int b0 = g_nbrk, c0 = g_ncont;
        ++g_brk_depth; ++g_cont_depth;
        stmt();
        --g_brk_depth; --g_cont_depth;
        patch_list(g_cont, c0, g_ncont, g_clen); g_ncont = c0;
        if (step_end > step_start) {
            int after = tp;
            tp = step_start;
            int sn = g_nnodes;
            gen_discard(expr());
            g_nnodes = sn;
            if (tp != step_end) error_at(cur(), "expected ')'");
            tp = after;
        }
        jmp_to(top);
        ra_loop(top, g_clen);
        chain_patch(fe, g_clen);
        patch_list(g_brk, b0, g_nbrk, g_clen); g_nbrk = b0;
        leave_scope();
        return;
    }
    if (consume_kw(KW_SWITCH)) {
        expect('(');
        Node* e = expr();
        check_scalar(e);
        if (is_flt(value_type(e->ty))) error_at(t, "switch on a floating value");
        e = conv(e, ty_int);
        expect(')');
        int tmp = alloc_local(ty_int);
        gen_expr(e);
        store_local(ty_int, tmp);
        g_nnodes = saved_nodes;
        int jd = jmp_fwd();
        int case0 = g_ncases, b0 = g_nbrk;
        ++g_brk_depth; ++g_in_switch;
        int saved_case_base = g_ncases;
        stmt();
        --g_brk_depth; --g_in_switch;
        int je = jmp_fwd();
        patch(jd, g_clen);
        e2(0x8B, 0x85); e4((u32)tmp);            /* mov eax, [ebp+tmp] */
        int def = -1;
        for (int i = case0; i < g_ncases; ++i) {
            if (g_cases[i].is_default) { def = g_cases[i].pos; continue; }
            e1(0x3D); e4((u32)g_cases[i].val);   /* cmp eax, imm */
            e2(0x0F, 0x84); e4((u32)(g_cases[i].pos - (g_clen + 4)));
        }
        if (def >= 0) jmp_to(def);
        else { int jx = jmp_fwd(); g_brk[g_nbrk++] = jx; }
        (void)saved_case_base;
        g_ncases = case0;
        patch(je, g_clen);
        patch_list(g_brk, b0, g_nbrk, g_clen); g_nbrk = b0;
        return;
    }
    if (consume_kw(KW_CASE)) {
        if (!g_in_switch) error_at(t, "'case' outside of a switch");
        int v = const_expr();
        expect(':');
        if (g_ncases >= 4096) error_at(t, "too many case labels");
        g_cases[g_ncases].val = v; g_cases[g_ncases].pos = here(); g_cases[g_ncases].is_default = 0; ++g_ncases;
        if (!is_p('}')) stmt();
        return;
    }
    if (consume_kw(KW_DEFAULT)) {
        if (!g_in_switch) error_at(t, "'default' outside of a switch");
        expect(':');
        g_cases[g_ncases].val = 0; g_cases[g_ncases].pos = here(); g_cases[g_ncases].is_default = 1; ++g_ncases;
        if (!is_p('}')) stmt();
        return;
    }
    if (consume_kw(KW_BREAK)) {
        if (!g_brk_depth) error_at(t, "'break' outside of a loop or switch");
        expect_semi();
        g_brk[g_nbrk++] = jmp_fwd();
        return;
    }
    if (consume_kw(KW_CONTINUE)) {
        if (!g_cont_depth) error_at(t, "'continue' outside of a loop");
        expect_semi();
        g_cont[g_ncont++] = jmp_fwd();
        return;
    }
    if (consume_kw(KW_RETURN)) {
        if (!consume(';')) {
            Node* e = expr();
            expect_semi();
            if (g_fn_ret->kind == TY_VOID) {
                if (e->ty->kind != TY_VOID) warn_at(t, "returning a value from a void function");
                gen_discard(e);
            } else if (g_fn_ret->kind == TY_STRUCT) {
                if (e->ty->kind != TY_STRUCT || e->ty->size != g_fn_ret->size || e->ty->mem != g_fn_ret->mem)
                    error_at(t, "returning an incompatible value");
                gen_expr(e);
                e3(0x8B, 0x4D, 0x08);                     /* mov ecx,[ebp+8]: the caller's place */
                store(g_fn_ret);                          /* copies; eax = that place */
            } else {
                check_scalar(e);
                gen_expr(conv(e, g_fn_ret));
                if (vclass(g_fn_ret) == VC_INT) cast_reg(g_fn_ret);
            }
            g_nnodes = saved_nodes;
        } else if (g_fn_ret->kind != TY_VOID) {
            gen_default_return();
        }
        gen_epilogue();
        return;
    }
    if (consume_kw(KW_GOTO)) {
        if (cur()->kind != T_ID) error_at(cur(), "label name expected");
        if (g_ngotos >= 1024) error_at(t, "too many gotos");
        g_gotos[g_ngotos].name = cur()->id; g_gotos[g_ngotos].tok = cur(); ++tp;
        expect_semi();
        g_gotos[g_ngotos++].pos = jmp_fwd();
        return;
    }
    if (is_label_start()) {
        for (int i = 0; i < g_nlabels; ++i) if (g_labels[i].name == cur()->id) error_id(cur(), "duplicate label '", cur()->id, "'");
        if (g_nlabels >= 512) error_at(t, "too many labels");
        g_labels[g_nlabels].name = cur()->id; g_labels[g_nlabels].pos = here(); g_labels[g_nlabels].tok = cur(); ++g_nlabels;
        tp += 2;
        if (!is_p('}')) stmt();
        return;
    }
    if (is_kw(KW_ELSE)) error_at(t, "'else' without a previous 'if'");
    if (is_kw(KW_STATIC_ASSERT)) { static_assert_decl(); return; }
    Node* e = expr();
    expect_semi();
    gen_discard(e);
    g_nnodes = saved_nodes;
}

static void compound_stmt(void) {
    expect('{');
    enter_scope();
    while (!consume('}')) {
        if (cur()->kind == T_EOF) error_at(cur(), "missing '}' at end of input");
        if (is_typename_tok(cur()) && !is_label_start()) {
            int saved = g_nnodes;
            local_declaration();
            g_nnodes = saved;
        } else stmt();
    }
    leave_scope();
}

static Sym* declare_function(Type* ty, int name, Tok* nt) {
    Sym* s = find_sym(name);
    if (g_depth == 0 && private_to_other_unit(s, g_decl_static) && (s->kind == S_VAR || s->kind == S_FUNC)) s = 0;
    if (s && s->kind == S_FUNC) {
        if (s->ty->ret->kind != ty->ret->kind && !s->prelude) error_id(nt, "conflicting types for '", name, "'");
        if (!ty->oldstyle) s->ty = ty;
        return s;
    }
    if (s && g_depth == 0 && s->kind != S_FUNC) error_id(nt, "'", name, "' redeclared as a function");
    s = new_sym(S_FUNC, name, ty);
    s->tok = nt;
    s->prelude = g_in_prelude;
    s->is_static = g_decl_static;
    s->unit = g_unit;
    scope_push_sym(s);
    g_globals[g_nglobals++] = s;
    return s;
}

static void function_definition(Type* ty, int name, Tok* nt) {
    int weak = g_decl_weak;
    Sym* fn = declare_function(ty, name, nt);
    int keep = 0, keep_offset = 0, keep_prelude = fn->prelude;                  /* a weak definition after a real one is compiled, then dropped */
    if (fn->defined) {
        if (weak && !fn->weak) { keep = 1; keep_offset = fn->offset; }   /* weak never replaces, not even the runtime's */
        else if (!(fn->prelude && !g_in_prelude) && !fn->weak) error_id(nt, "redefinition of '", name, "'");
    }
    fn->ty = ty;
    fn->defined = 1;
    fn->prelude = g_in_prelude;
    fn->offset = g_clen;
    if (ty->ret->kind == TY_STRUCT && !ty->ret->complete) error_at(nt, "function returns an incomplete struct");
    g_cur_fn = fn;
    g_fn_ret = ty->ret;
    g_in_function = 1;
    enter_scope();
    g_ra_pass = 1;
    g_ra_seq = 0;
    Sym* params[64];
    int nparams = 0;
    int off = ty->ret->kind == TY_STRUCT ? 12 : 8;   /* a struct result: its place comes first */
    for (Type* p = ty->params; p; p = p->next) {
        if (p->name) {
            Sym* s = new_sym(S_VAR, p->name, p);
            s->local = 1; s->offset = off; s->tok = p->name_tok;
            ra_new_local(s);
            if (nparams < 64) params[nparams++] = s;
            else ra_bad(s);
            scope_push_sym(s);
        }
        off += align_to(p->size < 4 ? 4 : p->size, 4);
    }
    for (int i = 0; i < nparams; ++i) if (params[i]->seq < MAX_RA) g_ra_lo[params[i]->seq] = g_clen;
    g_ra_nloops = 0;
    fn->calls = g_count_calls ? data_alloc(4, 4) : -1;
    /* what the second pass starts again from */
    const int body = tp, nfix = g_nfix, dlen = g_dlen, nfconst = g_nfconst, nglobals = g_nglobals;
    const int static_counter = g_static_counter, param_seq = g_ra_seq;
    for (;;) {
        g_frame = 0;
        g_nlabels = g_ngotos = 0;
        g_stored_end = -1;
        e1(0x55); e2(0x89, 0xE5);                   /* push ebp; mov ebp, esp */
        e2(0x81, 0xEC); int frame_at = g_clen; e4(0);
        if (fn->calls >= 0) { e2(0x83, 0x05); e_abs(0, SEC_DATA, fn->calls); e1(1); }   /* add dword [counter],1 */
        for (int i = 0; i < g_ra_nsave; ++i) {      /* mov [ebp+slot],reg */
            g_ra_save_off[i] = alloc_local(ty_int);
            e2(0x89, (u8)(0x85 | g_ra_save_reg[i] << 3)); e4((u32)g_ra_save_off[i]);
        }
        for (int i = 0; i < nparams; ++i)           /* mov reg,[ebp+param] */
            if (params[i]->reg) { e2(0x8B, (u8)(0x85 | params[i]->reg << 3)); e4((u32)params[i]->offset); }
        compound_stmt();
        gen_default_return();                       /* falling off the end returns 0 */
        gen_epilogue();
        put32(g_code + frame_at, (u32)align_to(g_frame, 16));
        for (int i = 0; i < g_ngotos; ++i) {
            int found = -1;
            for (int k = 0; k < g_nlabels; ++k) if (g_labels[k].name == g_gotos[i].name) found = g_labels[k].pos;
            if (found < 0) error_id(g_gotos[i].tok, "label '", g_gotos[i].name, "' used but not defined");
            patch(g_gotos[i].pos, found);
        }
        if (g_ra_pass == 2) break;
        /* the busiest locals that never have their address taken */
        static const u8 regs[3] = {3, 6, 7};        /* ebx, esi, edi */
        int n = g_ra_seq < MAX_RA ? g_ra_seq : MAX_RA;
        g_ra_nsave = 0;
        for (int i = 0; i < n; ++i) g_ra_reg[i] = 0;
        /* live ranges: first to last use, and a whole loop when a local
           declared before it is used in it (its value goes round) */
        for (int changed = 1; changed;) {
            changed = 0;
            for (int i = 0; i < n; ++i) {
                if (g_ra_bad[i] || g_ra_hi[i] < 0) continue;
                for (int k = 0; k < g_ra_nloops; ++k) {
                    const int t0 = g_ra_loops[k][0], t1 = g_ra_loops[k][1];
                    if (g_ra_decl[i] < t0 && g_ra_lo[i] < t1 && g_ra_hi[i] >= t0 && (g_ra_lo[i] > t0 || g_ra_hi[i] < t1)) {
                        if (g_ra_lo[i] > t0) g_ra_lo[i] = t0;
                        if (g_ra_hi[i] < t1) g_ra_hi[i] = t1;
                        changed = 1;
                    }
                }
            }
        }
        /* the busiest first, each in the first register free over its range */
        int used = 0;
        for (;;) {
            int best = -1;
            for (int i = 0; i < n; ++i)
                if (!g_ra_bad[i] && !g_ra_reg[i] && g_ra_hi[i] >= 0 && g_ra_uses[i] >= 6 && (best < 0 || g_ra_uses[i] > g_ra_uses[best])) best = i;
            if (best < 0) break;
            g_ra_bad[best] = 1;                     /* considered */
            for (int r = 0; r < 3; ++r) {
                int clash = 0;
                for (int i = 0; i < n && !clash; ++i)
                    if (g_ra_reg[i] == regs[r] && (g_ngotos || (g_ra_lo[best] <= g_ra_hi[i] && g_ra_lo[i] <= g_ra_hi[best]))) clash = 1;
                if (clash) continue;
                g_ra_reg[best] = regs[r];
                if (!(used & 1 << r)) { used |= 1 << r; g_ra_save_reg[g_ra_nsave++] = regs[r]; }
#ifdef KCC_RA_TRACE
                ostr("ra "); ostr(ident_str(fn->name)); ochar(' '); ostr(ident_str(g_ra_name[best])); ochar(' ');
                oint(regs[r]); ostr(" uses "); oint(g_ra_uses[best]); ostr(" range "); oint(g_ra_lo[best] - fn->offset);
                ochar('-'); oint(g_ra_hi[best] - fn->offset); ochar('\n');
#endif
                break;
            }
        }
        if (!g_ra_nsave) break;                     /* nothing gained: keep this code */
        tp = body;
        g_clen = fn->offset;
        k_memset(g_data + dlen, 0, (u32)(g_dlen - dlen));   /* data is expected zeroed */
        g_nfix = nfix; g_dlen = dlen; g_nfconst = nfconst; g_nglobals = nglobals;
        g_static_counter = static_counter;
        g_nnodes = 0; g_ninits = 0;
        g_ra_pass = 2;
        g_ra_seq = param_seq;
        for (int i = 0; i < nparams; ++i) params[i]->reg = params[i]->seq < MAX_RA ? g_ra_reg[params[i]->seq] : 0;
        g_quiet = 1;
    }
    g_ra_pass = 0; g_ra_nsave = 0; g_quiet = 0;
    g_in_function = 0;
    /* small functions are inlined at their later calls (not the runtime's
       or weak ones: a program's own definition may replace them) */
    fn->inl = 0;
    if (!keep && !weak && !g_in_prelude && !ty->variadic && !ty->oldstyle && ty->ret->kind != TY_VOID && ty->ret->kind != TY_STRUCT &&
        simple_body(body)) {
        int ok = 1;
        for (Type* p = ty->params; p; p = p->next)
            if (!p->name || p->kind == TY_STRUCT || p->kind == TY_ARRAY) ok = 0;
        if (ok) fn->inl = body + 1;
    }
    if (keep) { fn->offset = keep_offset; fn->prelude = keep_prelude; }
    else fn->weak = weak;
    leave_scope();
    g_nnodes = 0;
    g_ninits = 0;
}

static void top_level(void) {
    while (cur()->kind != T_EOF) {
        if (consume(';')) continue;
        if (is_kw(KW_STATIC_ASSERT)) { static_assert_decl(); continue; }
        Attr a = {0, 0, 0};
        Tok* start = cur();
        g_cur_tok = start;
        g_decl_weak = 0;
        while (g_unit < g_nunits && tp >= g_unit_start[g_unit]) ++g_unit;
        Type* base = declspec(&a);
        g_decl_static = a.is_static;
        if (consume(';')) continue;
        int first = 1;
        for (;;) {
            if (!first) expect(',');
            Type* ty = declarator(base);
            Tok* nt = g_dtok;
            int name = g_dname;
            if (!name) error_at(cur(), "name expected in declaration");
            if (a.is_typedef) {
                Sym* s = new_sym(S_TYPEDEF, name, ty); s->tok = nt; scope_push_sym(s);
            } else if (ty->kind == TY_FUNC) {
                if (first && is_p('{')) { function_definition(ty, name, nt); break; }
                declare_function(ty, name, nt);
            } else {
                if (ty->kind == TY_VOID) error_at(nt, "variable declared void");
                Sym* s = declare_global_var(ty, &a, nt, name);
                if (consume('=')) {
                    if (a.is_extern) warn_at(nt, "'extern' variable has an initializer");
                    global_initializer(s);
                    g_nnodes = 0; g_ninits = 0;
                }
            }
            first = 0;
            if (consume(';')) break;
            if (!is_p(',')) expect_semi();
        }
    }
}

/* ------------------------------------------------------------------ */
/* Linking and the ELF file                                            */
/* ------------------------------------------------------------------ */
static int g_code_off, g_data_off, g_bss_off;

static u32 sym_addr(Sym* s, Tok** where) {
    if (s->kind == S_FUNC) {
        if (!s->defined) { *where = s->tok; return 0xFFFFFFFFu; }
        return LOAD_BASE + (u32)g_code_off + (u32)s->offset;
    }
    if (s->sec == SEC_DATA) return LOAD_BASE + (u32)g_data_off + (u32)s->offset;
    return LOAD_BASE + (u32)g_bss_off + (u32)s->offset;
}


static int link_program(int entry) {
    /* tentative and static variables without initializer go to bss */
    for (int i = 0; i < g_nglobals; ++i) {
        Sym* s = g_globals[i];
        if (s->kind != S_VAR || s->sec) continue;
        if (s->ty->kind == TY_ARRAY && s->ty->len < 0) s->ty = array_of(s->ty->base, 1);
        int a = s->ty->align < 1 ? 1 : s->ty->align;
        g_bsslen = align_to(g_bsslen, a);
        s->sec = SEC_BSS; s->offset = g_bsslen;
        g_bsslen += s->ty->size;
    }
    g_code_off = (int)CODE_OFF;
#ifdef KOS_KCC_USER_COMPILER
    g_data_off = align_to(g_code_off + g_clen, 4096);
#else
    g_data_off = align_to(g_code_off + g_clen, 16);
#endif
    g_bss_off = align_to(g_data_off + g_dlen, 16);
    for (int i = 0; i < g_nfix; ++i) {
        Fix* f = &g_fix[i];
        u32 target;
        if (f->sym) {
            Tok* where = 0;
            target = sym_addr(f->sym, &where);
            if (target == 0xFFFFFFFFu) {
                if (where) show_location(where); else ostr("kcc: ");
                ostr("error: '"); ostr(ident_str(f->sym->name));
                ostr("' is declared and used but never defined\n");
                return -1;
            }
            target += (u32)f->toff;
        } else {
            u32 base = f->tsec == SEC_CODE ? (u32)g_code_off : f->tsec == SEC_DATA ? (u32)g_data_off : (u32)g_bss_off;
            target = LOAD_BASE + base + (u32)f->toff;
        }
        u8* at = (f->sec == SEC_CODE) ? g_code + f->pos : g_data + f->pos;
        if (f->kind == F_REL) {
            u32 here = LOAD_BASE + (u32)g_code_off + (u32)f->pos + 4;
            put32(at, target - here);
        } else put32(at, get32(at) + target);
    }
    /* ELF header and load segments */
    int filesz = g_data_off + g_dlen;
    int memsz = g_bss_off + g_bsslen;
    k_memset(g_out, 0, g_code_off);
    k_memset(g_out + g_code_off + g_clen, 0, g_data_off - g_code_off - g_clen);
    u8* h = g_out;
    h[0] = 0x7F; h[1] = 'E'; h[2] = 'L'; h[3] = 'F'; h[4] = 1; h[5] = 1; h[6] = 1;
    h[16] = 2; h[18] = 3; put32(h + 20, 1);
    put32(h + 24, LOAD_BASE + (u32)g_code_off + (u32)entry);
    put32(h + 28, 52);
    h[40] = 52; h[42] = 32; h[44] = 1; h[46] = 40;
#ifdef KOS_KCC_USER_COMPILER
    const int has_data = memsz > g_data_off;
    if (filesz > KOS_KCC_USER_IMAGE_MAX || memsz > KOS_USER_MEMORY_MAX) {
        ostr(filesz > KOS_KCC_USER_IMAGE_MAX ? "kcc: the program is larger than a Ring 3 program may be (2 MiB)\n"
                                              : "kcc: the program and its variables exceed the 16 MiB Ring 3 window\n");
        return -1;
    }
    put32(h + 36, KOS_KCC_USER_ELF_FLAGS);
    h[44] = (u8)(has_data ? 2 : 1);
#endif
    u8* ph = g_out + 52;
    put32(ph + 0, 1);
    put32(ph + 4, 0);
    put32(ph + 8, LOAD_BASE);
    put32(ph + 12, LOAD_BASE);
    put32(ph + 16, (u32)filesz);
    put32(ph + 20, (u32)memsz);
    put32(ph + 24, 7);
#ifdef KOS_KCC_USER_COMPILER
    put32(ph + 16, (u32)(g_code_off + g_clen));
    put32(ph + 20, (u32)(g_code_off + g_clen));
    put32(ph + 24, 5);
    if (has_data) {
        u8* rw = ph + 32;
        put32(rw, 1);
        put32(rw + 4, (u32)g_data_off);
        put32(rw + 8, LOAD_BASE + (u32)g_data_off);
        put32(rw + 12, LOAD_BASE + (u32)g_data_off);
        put32(rw + 16, (u32)g_dlen);
        put32(rw + 20, (u32)(memsz - g_data_off));
        put32(rw + 24, 6);
        put32(rw + 28, 4096);
    }
#endif
    put32(ph + 28, 0x1000);
    k_memcpy(g_out + g_data_off, g_data, g_dlen);
    return filesz;
}

/* ------------------------------------------------------------------ */
/* Driver                                                              */
/* ------------------------------------------------------------------ */
#ifndef KOS_KCC_USER_COMPILER
extern const char _binary_kcc_rt_c_start[];
extern const char _binary_kcc_rt_c_end[];
#endif

static void init_compiler(void) {
    for (int i = 0; g_keywords[i].s; ++i) g_idents[intern_c(g_keywords[i].s)].kw = g_keywords[i].kw;
    g_id_defined = intern_c("defined");
    g_id_va_args = intern_c("__VA_ARGS__");
    g_id_file = intern_c("__FILE__");
    g_id_line = intern_c("__LINE__");
    ty_void = new_type(TY_VOID, 1, 1);
    ty_char = new_type(TY_CHAR, 1, 1);
    ty_uchar = new_type(TY_CHAR, 1, 1); ty_uchar->uns = 1;
    ty_short = new_type(TY_SHORT, 2, 2);
    ty_ushort = new_type(TY_SHORT, 2, 2); ty_ushort->uns = 1;
    ty_int = new_type(TY_INT, 4, 4);
    ty_uint = new_type(TY_INT, 4, 4); ty_uint->uns = 1;
    ty_llong = new_type(TY_LLONG, 8, 4);
    ty_ullong = new_type(TY_LLONG, 8, 4); ty_ullong->uns = 1;
    ty_float = new_type(TY_FLOAT, 4, 4);
    ty_double = new_type(TY_DOUBLE, 8, 4);
    define_simple("__KOS__", "1");
#ifdef KOS_KCC_USER_COMPILER
    define_simple("__KOS_RING3__", "1");
#endif
    define_simple("__kcc__", "1");
    define_simple("__i386__", "1");
    define_simple("__STDC__", "1");
    g_errtok.file = -1;
}

static int is_bin_path(const char* path) {
    return path[0] == '/' && (path[1] | 32) == 'b' && (path[2] | 32) == 'i' &&
           (path[3] | 32) == 'n' && (!path[4] || path[4] == '/');
}

static void usage(void) {
    ostr("usage: kcc [-o OUT] [-D NAME[=VAL]] [-v] FILE.c...\n"
         "Compiles C programs into KOs executables.\n"
         "  -o OUT   output file (default: FILE.elf next to the first source)\n"
         "  -D N=V   define a macro\n"
         "  -v       show sizes\n"
         "  -M       list the address of every function (to read a fault address)\n"
         "  -P       count the calls of every function (its counter's address with -M)\n"
         "Run the result with ./NAME. /bin is reserved for the system's programs.\n");
}

static int kcc_main(void) {
    int argc = kos_argc();
    const char* srcs[16]; int nsrc = 0;
    const char* out = 0;
    int verbose = 0, project = 0, map = 0;
    init_compiler();
    g_project_root = 0;
    if (kcc_setjmp(&g_err_jb)) { oflush(); return 1; }
    for (int i = 1; i < argc; ++i) {
        const char* a = (const char*)kos_argv(i);
        if (!a) continue;
        if (k_streq(a, "-h") || k_streq(a, "--help")) { usage(); oflush(); return 0; }
        if (k_streq(a, "-o")) { if (i + 1 >= argc) { usage(); oflush(); return 1; } out = (const char*)kos_argv(++i); continue; }
        if (k_streq(a, "--project")) { project = 1; continue; }
        if (k_streq(a, "-v")) { verbose = 1; continue; }
        if (k_streq(a, "-M")) { map = 1; continue; }
        if (k_streq(a, "-P")) { g_count_calls = 1; continue; }
        if (a[0] == '-' && a[1] == 'D') {
            const char* d = a[2] ? a + 2 : (i + 1 < argc ? (const char*)kos_argv(++i) : "");
            char name[64]; int n = 0;
            while (d[n] && d[n] != '=' && n < 63) { name[n] = d[n]; ++n; }
            name[n] = 0;
            char* nm = str_alloc(n + 1); k_memcpy(nm, name, n + 1);
            define_simple(nm, d[n] == '=' ? d + n + 1 : "1");
            continue;
        }
        if (a[0] == '-') { ostr("kcc: unknown option "); ostr(a); ochar('\n'); usage(); oflush(); return 1; }
        if (nsrc < 16) srcs[nsrc++] = a;
        else { ostr("kcc: at most 16 source files\n"); oflush(); return 1; }
    }
    if (!nsrc) { usage(); oflush(); return 1; }

    const char* cwd = (const char*)kos_cwd();
    if (!cwd || !cwd[0]) cwd = "/";
    if (project) {
        if (!out) { ostr("kcc: --project requires an explicit output\n"); oflush(); return 1; }
        g_project_root = cwd;
    }

    /* Preserve legacy default names for short ASCII inputs. Use the complete
     * basename for VFAT inputs: never cut a UTF-8 character or pick a sibling. */
    char outbuf[KCC_PATH], absout[KCC_PATH];
    if (!out) {
        const char* s = srcs[0];
        int n = k_strlen(s), slash = -1, dot = -1;
        for (int i = 0; i < n; ++i) { if (s[i] == '/') slash = i; if (s[i] == '.') dot = i; }
        if (dot <= slash) dot = n;
        int bl = dot - slash - 1;
        if (!bl || slash + 1 + bl + 5 > KCC_PATH) {
            ostr("kcc: default output path too long; use -o\n"); oflush(); return 1;
        }
        k_memcpy(outbuf, s, slash + 1);
        k_memcpy(outbuf + slash + 1, s + slash + 1, bl);
        k_memcpy(outbuf + slash + 1 + bl, ".elf", 5);
        out = outbuf;
    }
    /* a project may write its program elsewhere (the IDE puts the builds of
       the shared examples in the user's home): only sources stay inside */
    const char* root = g_project_root;
    if (out[0] == '/') g_project_root = 0;
    const int out_ok = resolve_path(cwd, out, absout);
    g_project_root = root;
    if (!out_ok) {
        ostr("kcc: output path too long or outside project\n"); oflush(); return 1;
    }
    out = absout;
    if (is_bin_path(out)) {
        ostr("kcc: will not write into /bin: it holds the system's programs. Use -o to pick another place.\n");
        oflush(); return 1;
    }

    /* the runtime first, then the user's files */
#ifdef KOS_KCC_USER_COMPILER
    if (load_file("/.kcc/runtime.c", 0) != 0) { ostr("kcc: no runtime\n"); oflush(); return 1; }
#else
    SrcFile* rt = &g_files[g_nfiles++];
    k_memcpy(rt->name, "<kcc runtime>", 14);
    rt->buf = _binary_kcc_rt_c_start;
    rt->len = (int)(_binary_kcc_rt_c_end - _binary_kcc_rt_c_start);
#endif
    tokenize_file(0);
    int prelude_end = g_ntoks;
    for (int i = 0; i < nsrc; ++i) {
        char source[KCC_PATH];
        if (!resolve_path(cwd, srcs[i], source)) {
            ostr("kcc: source path too long or outside project\n"); oflush(); return 1;
        }
        int f = load_file(source, 0);
        if (f < 0) { ostr("kcc: cannot read "); ostr(srcs[i]); ochar('\n'); oflush(); return 1; }
        g_unit_start[g_nunits++] = g_ntoks;
        tokenize_file(f);
    }
#ifdef KOS_KCC_USER_COMPILER
    /* a program that draws with <kos/gfx3d.h> gets the renderer's sources */
    for (int i = 0; g_uses_gfx3d && g_sysfiles[i].name; ++i) {
        const char* n = g_sysfiles[i].name;
        int l = k_strlen(n);
        if (l < 16 || !k_memeq(n, "/.kcc/libgfx3d/", 15) || n[l - 1] != 'c') continue;
        int f = load_file(n, 0);
        g_unit_start[g_nunits++] = g_ntoks;
        tokenize_file(f);
    }
#endif
    Tok* eof = &g_toks[g_ntoks];
    k_memset(eof, 0, sizeof(*eof)); eof->kind = T_EOF; eof->file = g_nfiles - 1;
    eof->line = g_ntoks ? g_toks[g_ntoks - 1].line : 1;

    g_exit_sp = new_sym(S_VAR, intern_c("__kcc_exit_sp"), ty_int);
    g_globals[g_nglobals++] = g_exit_sp;
    g_fpcw = new_sym(S_VAR, intern_c("__kcc_fpcw"), ty_int);
    g_globals[g_nglobals++] = g_fpcw;

    /* parse the runtime, then the program (a user function replaces a runtime one) */
    tp = 0;
    g_in_prelude = 1;
    Tok saved = g_toks[prelude_end];
    g_toks[prelude_end].kind = T_EOF;
    top_level();
    g_toks[prelude_end] = saved;
    g_in_prelude = 0;
    top_level();

    Sym* mainf = find_sym(intern_c("main"));
    if (!mainf || mainf->kind != S_FUNC || !mainf->defined || mainf->prelude) {
        ostr("kcc: error: no main() function\n"); oflush(); return 1;
    }
#ifdef KOS_KCC_USER_COMPILER
    Sym* start = find_sym(intern_c("__kcc_start"));
    const int entry = g_clen;
    e2(0x31, 0xED);                            /* clear ebp */
    e3(0x8B, 0x0C, 0x24);                      /* ecx = argc */
    e3(0x8D, 0x54, 0x24); e1(4);               /* edx = argv */
    e3(0x83, 0xE4, 0xF0); e3(0x83, 0xEC, 8);
    gen_fpcw_init();
    e1(0x52); e1(0x51);
    e1(0xE8); add_fix(SEC_CODE, F_REL, g_clen, start, 0, 0); e4(0);
#else
    Sym* start = find_sym(intern_c("__kcc_start"));
    /* entry: save callee-saved registers and the stack (for exit), run main */
    int entry = g_clen;
    e1(0x55); e2(0x89, 0xE5); e1(0x53); e1(0x56); e1(0x57);
    e2(0x89, 0x25); e_abs(g_exit_sp, 0, 0);       /* mov [exit_sp], esp */
    e1(0xE8); add_fix(SEC_CODE, F_REL, g_clen, start, 0, 0); e4(0);
#endif
    gen_exit_stub();
    emit_ldivmod();

    int size = link_program(entry);
    if (size < 0) { oflush(); return 1; }
    int w = kos_writefile((const int8_t*)out, g_out, (uint32_t)size, 0);
    if (w != size) {
        ostr("kcc: cannot write "); ostr(out);
        if (w == -2) ostr(" (/bin holds the system's programs)");
        else if (w < 0) { ostr(" (error "); oint(w); ochar(')'); }
        ochar('\n'); oflush(); return 1;
    }
    if (map) {
        for (int i = 0; i < g_nglobals; ++i) {
            Sym* f = g_globals[i];
            if (f->kind != S_FUNC || !f->defined) continue;
            u32 at = LOAD_BASE + (u32)g_code_off + (u32)f->offset;
            char hex[9];
            for (int k = 0; k < 8; ++k) hex[k] = "0123456789abcdef"[(at >> (28 - 4 * k)) & 15];
            hex[8] = 0;
            ostr(hex); ochar(' '); ostr(ident_str(f->name));
            if (f->calls >= 0) {
                u32 c = LOAD_BASE + (u32)g_data_off + (u32)f->calls;
                for (int k = 0; k < 8; ++k) hex[k] = "0123456789abcdef"[(c >> (28 - 4 * k)) & 15];
                ochar(' '); ostr(hex);
            }
            ochar('\n');
        }
    }
    if (verbose) {
        ostr("kcc: code "); oint(g_clen); ostr(" bytes, data "); oint(g_dlen);
        ostr(", bss "); oint(g_bsslen); ostr(", file "); oint(size); ochar('\n');
    }
    ostr("kcc: "); ostr(out); ostr(" ("); oint(size); ostr(" bytes)\n");
    oflush();
    return 0;
}

/* kcc recurses deeply: run it on its own 512 KiB stack, not the shell's. */
#ifdef KOS_KCC_USER_COMPILER
static u8 g_stack[512 * 1024] __attribute__((aligned(16)));
#else
static u8 g_stack[512 * 1024] __attribute__((aligned(16)));
#endif
static int g_ret;
static u32 g_saved_esp;
static void run_on_stack(void) { g_ret = kcc_main(); }

#ifdef KOS_KCC_USER_COMPILER
int main(int argc, char** argv) {
    kcc_argc = argc;
    kcc_argv = argv;
    if (kcc_call(KOS_SC_PROCESS_INFO, (uint32_t)&kcc_process, sizeof(kcc_process), 0)) return 1;
#else
int main(void) {
#endif
#ifdef KCC_HOST_IO
    (void)g_saved_esp;
    run_on_stack();
    fflush(stdout);
    return g_ret;
#endif
    __asm__ volatile(
        "movl %%esp, %0\n\t"
        "movl %1, %%esp\n\t"
        "call *%2\n\t"
        "movl %0, %%esp\n\t"
        : "=m"(g_saved_esp)
        : "r"(g_stack + sizeof(g_stack) - 16), "r"(run_on_stack)
        : "eax", "ecx", "edx", "memory");
    return g_ret;
}
