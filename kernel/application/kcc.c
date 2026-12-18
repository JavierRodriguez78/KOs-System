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
#include <lib/libc/stdio.h>
#include <lib/libc/stdint.h>
#ifdef KOS_KCC_USER_COMPILER
#include "../user/kcc_io.h"
#endif

typedef unsigned int u32;
typedef unsigned char u8;

/* ------------------------------------------------------------------ */
/* Limits and pools (all static: they live in the program's bss)       */
/* ------------------------------------------------------------------ */
#ifdef KOS_KCC_USER_COMPILER
/* Small frontend profile for the bounded Ring 3 ELF loader. */
#define MAX_FILES     12
#define FILE_POOL     (64 * 1024)
#define STR_POOL      (16 * 1024)
#define MAX_TOKS      2800
#define MAX_MACRO_BUFFER 512
#define MAX_IDENTS    1024
#define MAX_MACROS    128
#define MAX_MTOKS     1000
#define MAX_PB        512
#define MAX_HS        2000
#define MAX_TYPES     512
#define MAX_MEMBERS   256
#define MAX_SYMS      512
#define MAX_SCOPE     512
#define MAX_NODES     2000
#define MAX_INITS     1200
#define MAX_CODE      (32 * 1024)
#define MAX_DATA      (16 * 1024)
#define MAX_FIX       3000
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
    int kind;
    int id;              /* identifier id or punctuator */
    int val;             /* number */
    const char* str;     /* string literal bytes */
    int len;
    const char* pos;     /* source text */
    int slen;
    int file, line;
    int hs;              /* macro hide set */
    u8 bol, space, uns;
} Tok;

enum {
    KW_NONE, KW_VOID, KW_CHAR, KW_SHORT, KW_INT, KW_LONG, KW_SIGNED, KW_UNSIGNED, KW_BOOL,
    KW_FLOAT, KW_DOUBLE, KW_STRUCT, KW_UNION, KW_ENUM, KW_TYPEDEF, KW_STATIC, KW_EXTERN,
    KW_CONST, KW_VOLATILE, KW_INLINE, KW_REGISTER, KW_AUTO, KW_RESTRICT,
    KW_IF, KW_ELSE, KW_WHILE, KW_DO, KW_FOR, KW_RETURN, KW_BREAK, KW_CONTINUE,
    KW_SWITCH, KW_CASE, KW_DEFAULT, KW_SIZEOF, KW_GOTO,
    KW_VA_START, KW_VA_ARG, KW_VA_END, KW_EXIT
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
    {"__builtin_va_end", KW_VA_END}, {"__builtin_exit", KW_EXIT}, {0, 0}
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
static void warn_at(const Tok* t, const char* msg) {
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
static int load_file(const char* path, const Tok* where) {
    if (k_strlen(path) >= (int)sizeof(g_files[0].name)) error_at(where, "source path too long");
    if (g_nfiles >= MAX_FILES) error_at(where, "too many source files");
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
        u32 v = 0; int base = 10;
        if (c == '0' && (p[1] == 'x' || p[1] == 'X')) {
            base = 16; p += 2;
            if (hexval(*p) < 0) lex_error(S, "invalid hex number");
            while (hexval(*p) >= 0) v = v * 16 + (u32)hexval(*p++);
        } else if (c == '0') {
            base = 8;
            while (*p >= '0' && *p <= '7') v = v * 8 + (u32)(*p++ - '0');
        } else {
            while (is_digit(*p)) v = v * 10 + (u32)(*p++ - '0');
        }
        if (*p == '.' || ((*p == 'e' || *p == 'E') && base == 10)) {
            S->p = p; lex_error(S, "floating point numbers are not supported");
        }
        int uns = 0, nl = 0;
        for (;;) {
            if (*p == 'u' || *p == 'U') { uns = 1; ++p; }
            else if (*p == 'l' || *p == 'L') { ++nl; ++p; }
            else break;
        }
        if (nl >= 2) { S->p = p; lex_error(S, "long long is not supported (int and long are 32-bit)"); }
        if (is_idchar(*p)) { S->p = p; lex_error(S, "invalid number suffix"); }
        if (v > 0x7FFFFFFFu) uns = 1;
        t->kind = T_NUM; t->val = (int)v; t->uns = (u8)uns;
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
    if (t->kind == T_NUM) return t->val;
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
    "inttypes.h", "memory.h", "malloc.h", "iso646.h", "kos/gfx.h", "kos/gfx3d.h", 0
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
        if (!k_streq(name, "stdio.h"))
            lex_error(S, "Ring 3 pilot only supplies <stdio.h> (puts and putchar)");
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
    if (!resolve_path(base, name, path))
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
enum { TY_VOID, TY_CHAR, TY_SHORT, TY_INT, TY_PTR, TY_ARRAY, TY_FUNC, TY_STRUCT };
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

static Type* pointer_to(Type* base) { Type* t = new_type(TY_PTR, 4, 4); t->base = base; t->uns = 1; return t; }
static Type* array_of(Type* base, int len) {
    Type* t = new_type(TY_ARRAY, len < 0 ? 0 : base->size * len, base->align);
    t->base = base; t->len = len; return t;
}
static Type* func_type(Type* ret) { Type* t = new_type(TY_FUNC, 1, 1); t->ret = ret; return t; }
static int is_integer(Type* t) { return t->kind == TY_CHAR || t->kind == TY_SHORT || t->kind == TY_INT; }
static int is_ptrlike(Type* t) { return t->kind == TY_PTR || t->kind == TY_ARRAY; }
static int is_scalar(Type* t) { return is_integer(t) || t->kind == TY_PTR; }
static int align_to(int n, int a) { return (n + a - 1) / a * a; }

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
    int is_tag;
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
static u8 g_code[MAX_CODE];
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
static int jz_fwd(void) { e2(0x85, 0xC0); e2(0x0F, 0x84); int p = g_clen; e4(0); return p; }
static int jnz_fwd(void) { e2(0x85, 0xC0); e2(0x0F, 0x85); int p = g_clen; e4(0); return p; }
static void patch(int at, int target) { put32(g_code + at, (u32)(target - (at + 4))); }
static void jmp_to(int target) { e1(0xE9); e4((u32)(target - (g_clen + 4))); }

/* ------------------------------------------------------------------ */
/* Expression trees                                                    */
/* ------------------------------------------------------------------ */
enum {
    N_NUM, N_STR, N_VAR, N_MEMBER, N_DEREF, N_ADDR, N_CALL, N_ASSIGN, N_OPASSIGN, N_INC,
    N_ADD, N_SUB, N_MUL, N_DIV, N_MOD, N_AND, N_OR, N_XOR, N_SHL, N_SHR,
    N_EQ, N_NE, N_LT, N_LE, N_LOGAND, N_LOGOR, N_NOT, N_BNOT, N_NEG,
    N_COND, N_COMMA, N_CAST, N_EXIT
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
static Node* new_num(int v, Tok* t) { Node* n = new_node(N_NUM, t); n->val = v; n->ty = ty_int; return n; }

/* Integer promotion / usual arithmetic conversion */
static Type* arith_type(Type* a, Type* b) {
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

static void check_value(Node* n) {
    if (n->ty->kind == TY_VOID) error_at(n->tok, "void value not ignored as it ought to be");
}
static void check_scalar(Node* n) {
    check_value(n);
    if (n->ty->kind == TY_STRUCT) error_at(n->tok, "a struct cannot be used here");
}

static Node* new_binary(int kind, Node* a, Node* b, Tok* t) {
    check_scalar(a); check_scalar(b);
    Node* n = new_node(kind, t); n->a = a; n->b = b;
    Type* ta = value_type(a->ty); Type* tb = value_type(b->ty);
    if (kind == N_EQ || kind == N_NE || kind == N_LT || kind == N_LE) {
        n->ty = ty_int;
        n->uns = (ta->kind == TY_PTR || tb->kind == TY_PTR || arith_type(ta, tb)->uns);
        return n;
    }
    if (ta->kind == TY_PTR || tb->kind == TY_PTR) error_at(t, "invalid operands (pointer) to this operator");
    n->ty = arith_type(ta, tb);
    n->uns = n->ty->uns;
    if (kind == N_SHL || kind == N_SHR) { n->ty = arith_type(ta, ta); n->uns = n->ty->uns; }
    return n;
}

static Node* fold(Node* n) {
    if (n->a && n->b && n->a->kind == N_NUM && n->b->kind == N_NUM) {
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
    if (is_integer(ta) && is_integer(tb)) return fold(new_binary(N_ADD, a, b, t));
    if (ta->kind == TY_PTR && tb->kind == TY_PTR) error_at(t, "cannot add two pointers");
    if (is_integer(ta)) { Node* x = a; a = b; b = x; Type* y = ta; ta = tb; tb = y; }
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
    if (is_integer(ta) && is_integer(tb)) return fold(new_binary(N_SUB, a, b, t));
    if (ta->kind == TY_PTR && is_integer(tb)) {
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

static Node* new_assign(Node* a, Node* b, Tok* t) {
    check_lvalue(a, t);
    check_value(b);
    if (a->ty->kind == TY_STRUCT || b->ty->kind == TY_STRUCT) {
        if (a->ty != b->ty && !(a->ty->kind == TY_STRUCT && b->ty->kind == TY_STRUCT && a->ty->size == b->ty->size && a->ty->mem == b->ty->mem))
            error_at(t, "incompatible types in struct assignment");
    }
    Node* n = new_node(N_ASSIGN, t); n->a = a; n->b = b; n->ty = a->ty;
    return n;
}

/* ------------------------------------------------------------------ */
/* Code generation                                                     */
/* ------------------------------------------------------------------ */
static Sym* g_exit_sp;                      /* saved stack of the entry stub */

static void gen_expr(Node* n);

static void load(Type* ty) {
    switch (ty->kind) {
        case TY_ARRAY: case TY_STRUCT: case TY_FUNC: return;
        case TY_CHAR: e3(0x0F, ty->uns ? 0xB6 : 0xBE, 0x00); return;
        case TY_SHORT: e3(0x0F, ty->uns ? 0xB7 : 0xBF, 0x00); return;
        default: e2(0x8B, 0x00); return;
    }
}
static void cast_reg(Type* ty) {
    if (ty->kind == TY_CHAR) e3(0x0F, ty->uns ? 0xB6 : 0xBE, 0xC0);
    else if (ty->kind == TY_SHORT) e3(0x0F, ty->uns ? 0xB7 : 0xBF, 0xC0);
}
/* store eax to [ecx] */
static void store(Type* ty) {
    switch (ty->kind) {
        case TY_CHAR: e2(0x88, 0x01); return;
        case TY_SHORT: e3(0x66, 0x89, 0x01); return;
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

static void gen_addr(Node* n) {
    switch (n->kind) {
        case N_VAR:
            if (n->var->kind == S_VAR && n->var->local) { e2(0x8D, 0x85); e4((u32)n->var->offset); }
            else { e1(0xB8); e_abs(n->var, 0, 0); }
            return;
        case N_DEREF: gen_expr(n->a); return;
        case N_MEMBER:
            gen_addr(n->a);
            if (n->off) { e1(0x05); e4((u32)n->off); }
            return;
        case N_COMMA: gen_expr(n->a); gen_addr(n->b); return;
        case N_STR: e1(0xB8); e_abs(0, SEC_DATA, n->off); return;
        default: error_at(n->tok, "this expression has no address");
    }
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

static void gen_call(Node* n) {
    Node* fn = n->a;
    int direct = (fn->kind == N_VAR && fn->var->kind == S_FUNC);
    if (!direct) { gen_expr(fn); e1(0x50); }
    int nargs = 0;
    for (Node* a = n->b; a; a = a->next) {
        gen_expr(a);
        e1(0x50);
        ++nargs;
    }
    /* arguments were pushed left to right: reverse them (cdecl) */
    for (int i = 0; i < nargs / 2; ++i) {
        int j = nargs - 1 - i;
        e3(0x8B, 0x84, 0x24); e4((u32)(4 * i));
        e3(0x8B, 0x8C, 0x24); e4((u32)(4 * j));
        e3(0x89, 0x8C, 0x24); e4((u32)(4 * i));
        e3(0x89, 0x84, 0x24); e4((u32)(4 * j));
    }
    if (direct) { e1(0xE8); add_fix(SEC_CODE, F_REL, g_clen, fn->var, 0, 0); e4(0); }
    else { e3(0x8B, 0x84, 0x24); e4((u32)(4 * nargs)); e2(0xFF, 0xD0); }
    int pop = 4 * nargs + (direct ? 0 : 4);
    if (pop) { e2(0x81, 0xC4); e4((u32)pop); }
    cast_reg(n->ty);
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

static void gen_expr(Node* n) {
    g_cur_tok = n->tok;
    switch (n->kind) {
        case N_NUM: e1(0xB8); e4((u32)n->val); return;
        case N_STR: gen_addr(n); return;
        case N_VAR: case N_MEMBER: gen_addr(n); load(n->ty); return;
        case N_DEREF: gen_expr(n->a); load(n->ty); return;
        case N_ADDR: gen_addr(n->a); return;
        case N_CALL: gen_call(n); return;
        case N_ASSIGN:
            gen_addr(n->a); e1(0x50);
            gen_expr(n->b);
            e1(0x59);
            store(n->a->ty);
            if (n->a->ty->kind != TY_STRUCT) cast_reg(n->a->ty);
            return;
        case N_OPASSIGN:
            gen_addr(n->a); e1(0x50);
            load(n->a->ty); e1(0x50);
            gen_expr(n->b);
            e2(0x89, 0xC1); e1(0x58);
            binop(n->val, n->uns);
            e1(0x59);
            store(n->a->ty);
            cast_reg(n->a->ty);
            return;
        case N_INC:
            gen_addr(n->a);
            e2(0x89, 0xC1);                       /* mov ecx, eax */
            load(n->a->ty);
            if (n->off) e1(0x50);                 /* post: keep the old value */
            e1(0x05); e4((u32)n->val);
            store(n->a->ty);
            if (n->off) e1(0x58); else cast_reg(n->a->ty);
            return;
        case N_ADD: case N_SUB: case N_MUL: case N_DIV: case N_MOD: case N_AND: case N_OR:
        case N_XOR: case N_SHL: case N_SHR: case N_EQ: case N_NE: case N_LT: case N_LE:
            gen_expr(n->a); e1(0x50);
            gen_expr(n->b);
            e2(0x89, 0xC1); e1(0x58);
            binop(n->kind, n->uns);
            return;
        case N_LOGAND: {
            gen_expr(n->a); int f1 = jz_fwd();
            gen_expr(n->b); int f2 = jz_fwd();
            e1(0xB8); e4(1); int j = jmp_fwd();
            patch(f1, g_clen); patch(f2, g_clen);
            e2(0x31, 0xC0);
            patch(j, g_clen);
            return;
        }
        case N_LOGOR: {
            gen_expr(n->a); int t1 = jnz_fwd();
            gen_expr(n->b); int t2 = jnz_fwd();
            e2(0x31, 0xC0); int j = jmp_fwd();
            patch(t1, g_clen); patch(t2, g_clen);
            e1(0xB8); e4(1);
            patch(j, g_clen);
            return;
        }
        case N_NOT: gen_expr(n->a); e2(0x85, 0xC0); e3(0x0F, 0x94, 0xC0); e3(0x0F, 0xB6, 0xC0); return;
        case N_BNOT: gen_expr(n->a); e2(0xF7, 0xD0); return;
        case N_NEG: gen_expr(n->a); e2(0xF7, 0xD8); return;
        case N_COND: {
            gen_expr(n->c); int fe = jz_fwd();
            gen_expr(n->a); int j = jmp_fwd();
            patch(fe, g_clen);
            gen_expr(n->b);
            patch(j, g_clen);
            return;
        }
        case N_COMMA: gen_expr(n->a); gen_expr(n->b); return;
        case N_CAST:
            gen_expr(n->a);
            if (n->ty->kind == TY_CHAR || n->ty->kind == TY_SHORT) cast_reg(n->ty);
            return;
        case N_EXIT: gen_expr(n->a); gen_exit_stub(); return;
    }
    error_at(n->tok, "internal error: unknown expression");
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
static int eval_rel(Node* n, Rel* r) {
    switch (n->kind) {
        case N_NUM: return n->val;
        case N_STR: return eval_addr(n, r);
        case N_VAR:
            if (n->ty->kind == TY_ARRAY || n->ty->kind == TY_FUNC) return eval_addr(n, r);
            break;
        case N_ADDR: return eval_addr(n->a, r);
        case N_CAST: {
            int v = eval_rel(n->a, r);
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

static Type* declspec(Attr* attr) {
    int nvoid = 0, nchar = 0, nshort = 0, nint = 0, nlong = 0, nsigned = 0, nuns = 0;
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
        if (k == KW_FLOAT || k == KW_DOUBLE) error_at(t, "floating point (float/double) is not supported");
        if (k == KW_STRUCT || k == KW_UNION) {
            if (ty || nvoid + nchar + nshort + nint + nlong + nsigned + nuns) error_at(t, "invalid type");
            ++tp; ty = struct_decl(k == KW_UNION); continue;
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
        if (!k && t->kind == T_ID && !ty && !(nvoid + nchar + nshort + nint + nlong + nsigned + nuns)) {
            Sym* s = find_sym(t->id);
            if (s && s->kind == S_TYPEDEF) { ty = s->ty; ++tp; continue; }
        }
        break;
    }
    if (ty) {
        if (nvoid + nchar + nshort + nint + nlong + nsigned + nuns) error_at(start, "invalid combination of types");
        return ty;
    }
    if (nlong >= 2) error_at(start, "long long is not supported (int and long are 32-bit)");
    if (nsigned && nuns) error_at(start, "both signed and unsigned");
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
        if (pt->kind == TY_STRUCT) error_at(nt ? nt : cur(), "passing structs by value is not supported (use a pointer)");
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
    if (cur()->kind == T_ID && !g_idents[cur()->id].kw) { name = cur()->id; nt = cur(); ++tp; }
    ty = type_suffix(ty);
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
        if (a->ty->kind == TY_STRUCT) error_at(a->tok, "passing structs by value is not supported (use a pointer)");
        if (param) {
            if (is_integer(param) && is_integer(a->ty) && param->size < 4) a = new_cast(a, param, a->tok);
            param = param->next;
        } else if (!ft->variadic && !ft->oldstyle) {
            error_at(a->tok, "too many arguments in function call");
        }
        last->next = a; last = a;
        ++nargs;
    }
    if (param) error_at(t, "too few arguments in function call");
    n->b = head.next;
    n->val = nargs;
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
            Node* p = new_add(new_cast(addr, pointer_to(ty_char), t), new_num(4, t), t);
            return new_assign(ap, p, t);
        }
        if (k == KW_VA_ARG) {
            ++tp; expect('(');
            Node* ap = assign_expr(); expect(',');
            Type* ty = type_name(); expect(')');
            Node* step = new_assign(ap, new_add(ap, new_num(4, t), t), t);
            Node* at = new_cast(new_sub(ap, new_num(4, t), t), pointer_to(ty), t);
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
        Node* n = new_node(N_VAR, t); n->var = s; n->ty = s->ty;
        return n;
    }
    error_at(t, "expression expected");
    return 0;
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
        if (e->kind == N_NUM) { Node* r = new_num(-e->val, t); r->ty = e->ty; return r; }
        Node* n = new_node(N_NEG, t); n->a = e; n->ty = arith_type(value_type(e->ty), ty_int); return n;
    }
    if (consume('!')) {
        Node* e = cast_expr(); check_scalar(e);
        if (e->kind == N_NUM) return new_num(!e->val, t);
        Node* n = new_node(N_NOT, t); n->a = e; n->ty = ty_int; return n;
    }
    if (consume('~')) {
        Node* e = cast_expr(); check_scalar(e);
        if (e->kind == N_NUM) { Node* r = new_num(~e->val, t); r->ty = e->ty; return r; }
        Node* n = new_node(N_BNOT, t); n->a = e; n->ty = arith_type(value_type(e->ty), ty_int); return n;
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
        if (e->kind == N_NUM && is_integer(ty)) {
            int v = e->val;
            if (ty->kind == TY_CHAR) v = ty->uns ? (int)(u8)v : (int)(signed char)v;
            if (ty->kind == TY_SHORT) v = ty->uns ? (int)(unsigned short)v : (int)(short)v;
            Node* r = new_num(v, t); r->ty = ty; return r;
        }
        return new_cast(e, ty, t);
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
    if (is_integer(ta) && is_integer(tb)) n->ty = arith_type(ta, tb);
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
    return in;
}

/* Writes a global initializer into the data section. */
static void write_global_init(Init* in, int off) {
    Type* ty = in->ty;
    if (in->expr) {
        if (ty->kind == TY_STRUCT) error_at(in->expr->tok, "initializer element is not constant");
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
static Sym* g_cur_fn;
static int g_brk[4096], g_nbrk;
static int g_cont[4096], g_ncont;
static int g_brk_depth, g_cont_depth;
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

/* Declares a global (or static) variable; returns its symbol. */
static Sym* declare_global_var(Type* ty, Attr* a, Tok* nt, int name) {
    Sym* s = find_sym(name);
    if (s && s->kind == S_VAR && !s->local && in_current_scope(s)) {
        if (s->ty->kind == TY_ARRAY && s->ty->len < 0 && ty->kind == TY_ARRAY) s->ty = ty;
        return s;
    }
    if (s && in_current_scope(s) && s->kind != S_VAR) error_id(nt, "'", name, "' redeclared as a different kind of symbol");
    s = new_sym(S_VAR, name, ty);
    s->tok = nt;
    (void)a;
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
        if (consume('=')) {
            Init* in = initializer2(ty);
            s->ty = in->ty;
            if (s->ty->kind == TY_STRUCT && !s->ty->complete) error_at(nt, "variable has incomplete type");
            s->offset = alloc_local(s->ty);
            scope_push_sym(s);
            if (s->ty->kind == TY_ARRAY || (s->ty->kind == TY_STRUCT && !in->expr)) zero_local(s->offset, s->ty->size);
            gen_local_init(in, s->offset);
        } else {
            if (ty->kind == TY_ARRAY && ty->len < 0) error_at(nt, "array size missing");
            if (ty->kind == TY_STRUCT && !ty->complete) error_at(nt, "variable has incomplete type");
            s->offset = alloc_local(ty);
            scope_push_sym(s);
        }
    }
}

static int is_label_start(void) { return cur()->kind == T_ID && !g_idents[cur()->id].kw && is_p_at(tp + 1, ':'); }

static void gen_cond(Node* n) { check_scalar(n); gen_expr(n); }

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
        expect('('); gen_cond(expr()); expect(')');
        int fe = jz_fwd();
        g_nnodes = saved_nodes;
        stmt();
        if (consume_kw(KW_ELSE)) {
            int j = jmp_fwd();
            patch(fe, g_clen);
            stmt();
            patch(j, g_clen);
        } else patch(fe, g_clen);
        return;
    }
    if (consume_kw(KW_WHILE)) {
        int top = g_clen;
        expect('('); gen_cond(expr()); expect(')');
        int fe = jz_fwd();
        g_nnodes = saved_nodes;
        int b0 = g_nbrk, c0 = g_ncont;
        ++g_brk_depth; ++g_cont_depth;
        stmt();
        --g_brk_depth; --g_cont_depth;
        patch_list(g_cont, c0, g_ncont, top); g_ncont = c0;
        jmp_to(top);
        patch(fe, g_clen);
        patch_list(g_brk, b0, g_nbrk, g_clen); g_nbrk = b0;
        return;
    }
    if (consume_kw(KW_DO)) {
        int top = g_clen;
        int b0 = g_nbrk, c0 = g_ncont;
        ++g_brk_depth; ++g_cont_depth;
        stmt();
        --g_brk_depth; --g_cont_depth;
        if (!consume_kw(KW_WHILE)) error_at(cur(), "expected 'while' after 'do' body");
        patch_list(g_cont, c0, g_ncont, g_clen); g_ncont = c0;
        expect('('); gen_cond(expr()); expect(')'); expect_semi();
        g_nnodes = saved_nodes;
        int tb = jnz_fwd();
        patch(tb, top);
        patch_list(g_brk, b0, g_nbrk, g_clen); g_nbrk = b0;
        return;
    }
    if (consume_kw(KW_FOR)) {
        expect('(');
        enter_scope();
        if (is_typename_tok(cur())) local_declaration();
        else if (!consume(';')) { gen_expr(expr()); expect(';'); }
        g_nnodes = saved_nodes;
        int top = g_clen;
        int fe = -1;
        if (!consume(';')) { gen_cond(expr()); expect(';'); fe = jz_fwd(); }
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
            gen_expr(expr());
            g_nnodes = sn;
            if (tp != step_end) error_at(cur(), "expected ')'");
            tp = after;
        }
        jmp_to(top);
        if (fe >= 0) patch(fe, g_clen);
        patch_list(g_brk, b0, g_nbrk, g_clen); g_nbrk = b0;
        leave_scope();
        return;
    }
    if (consume_kw(KW_SWITCH)) {
        expect('(');
        Node* e = expr();
        check_scalar(e);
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
        g_cases[g_ncases].val = v; g_cases[g_ncases].pos = g_clen; g_cases[g_ncases].is_default = 0; ++g_ncases;
        if (!is_p('}')) stmt();
        return;
    }
    if (consume_kw(KW_DEFAULT)) {
        if (!g_in_switch) error_at(t, "'default' outside of a switch");
        expect(':');
        g_cases[g_ncases].val = 0; g_cases[g_ncases].pos = g_clen; g_cases[g_ncases].is_default = 1; ++g_ncases;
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
                gen_expr(e);
            } else {
                check_scalar(e);
                gen_expr(e);
                cast_reg(g_fn_ret);
            }
            g_nnodes = saved_nodes;
        } else if (g_fn_ret->kind != TY_VOID) {
            e2(0x31, 0xC0);
        }
        e2(0x89, 0xEC); e1(0x5D); e1(0xC3);       /* mov esp,ebp; pop ebp; ret */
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
        g_labels[g_nlabels].name = cur()->id; g_labels[g_nlabels].pos = g_clen; g_labels[g_nlabels].tok = cur(); ++g_nlabels;
        tp += 2;
        if (!is_p('}')) stmt();
        return;
    }
    if (is_kw(KW_ELSE)) error_at(t, "'else' without a previous 'if'");
    Node* e = expr();
    expect_semi();
    gen_expr(e);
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
    if (s && s->kind == S_FUNC) {
        if (s->ty->ret->kind != ty->ret->kind && !s->prelude) error_id(nt, "conflicting types for '", name, "'");
        if (!ty->oldstyle) s->ty = ty;
        return s;
    }
    if (s && g_depth == 0 && s->kind != S_FUNC) error_id(nt, "'", name, "' redeclared as a function");
    s = new_sym(S_FUNC, name, ty);
    s->tok = nt;
    s->prelude = g_in_prelude;
    scope_push_sym(s);
    g_globals[g_nglobals++] = s;
    return s;
}

static void function_definition(Type* ty, int name, Tok* nt) {
    Sym* fn = declare_function(ty, name, nt);
    if (fn->defined && !(fn->prelude && !g_in_prelude)) error_id(nt, "redefinition of '", name, "'");
    fn->ty = ty;
    fn->defined = 1;
    fn->prelude = g_in_prelude;
    fn->offset = g_clen;
    if (ty->ret->kind == TY_STRUCT) error_at(nt, "returning structs by value is not supported (use a pointer)");
    g_cur_fn = fn;
    g_fn_ret = ty->ret;
    g_frame = 0;
    g_nlabels = g_ngotos = 0;
    enter_scope();
    int off = 8;
    for (Type* p = ty->params; p; p = p->next) {
        if (p->name) {
            Sym* s = new_sym(S_VAR, p->name, p);
            s->local = 1; s->offset = off; s->tok = p->name_tok;
            scope_push_sym(s);
        }
        off += 4;
    }
    e1(0x55); e2(0x89, 0xE5);                   /* push ebp; mov ebp, esp */
    e2(0x81, 0xEC); int frame_at = g_clen; e4(0);
    compound_stmt();
    e2(0x31, 0xC0);                             /* falling off the end returns 0 */
    e2(0x89, 0xEC); e1(0x5D); e1(0xC3);
    put32(g_code + frame_at, (u32)align_to(g_frame, 16));
    for (int i = 0; i < g_ngotos; ++i) {
        int found = -1;
        for (int k = 0; k < g_nlabels; ++k) if (g_labels[k].name == g_gotos[i].name) found = g_labels[k].pos;
        if (found < 0) error_id(g_gotos[i].tok, "label '", g_gotos[i].name, "' used but not defined");
        patch(g_gotos[i].pos, found);
    }
    leave_scope();
    g_nnodes = 0;
    g_ninits = 0;
}

static void top_level(void) {
    while (cur()->kind != T_EOF) {
        if (consume(';')) continue;
        Attr a = {0, 0, 0};
        Tok* start = cur();
        g_cur_tok = start;
        Type* base = declspec(&a);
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

static u8 g_out[MAX_CODE + MAX_DATA + 4096];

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
    k_memset(g_out, 0, g_data_off);
    u8* h = g_out;
    h[0] = 0x7F; h[1] = 'E'; h[2] = 'L'; h[3] = 'F'; h[4] = 1; h[5] = 1; h[6] = 1;
    h[16] = 2; h[18] = 3; put32(h + 20, 1);
    put32(h + 24, LOAD_BASE + (u32)g_code_off + (u32)entry);
    put32(h + 28, 52);
    h[40] = 52; h[42] = 32; h[44] = 1; h[46] = 40;
#ifdef KOS_KCC_USER_COMPILER
    const int has_data = memsz > g_data_off;
    if (filesz > KOS_KCC_USER_IMAGE_MAX || memsz > 256 * 4096) {
        ostr("kcc: Ring 3 image exceeds the pilot limit\n");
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
    k_memcpy(g_out + g_code_off, g_code, g_clen);
    k_memcpy(g_out + g_data_off, g_data, g_dlen);
    return filesz;
}

/* ------------------------------------------------------------------ */
/* Driver                                                              */
/* ------------------------------------------------------------------ */
#ifdef KOS_KCC_USER_COMPILER
static const char user_prelude[] =
    "int __kcc_console_write(const char *, unsigned);\n"
    "int putchar(int c) { char b = c; return __kcc_console_write(&b, 1) == 1 ? c : -1; }\n"
    "int puts(const char *s) { while (*s) { if (putchar(*s++) < 0) return -1; }"
    " return putchar(10) < 0 ? -1 : 0; }\n";
#else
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
    define_simple("__KOS__", "1");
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
         "Run the result with ./NAME. /bin is reserved for the system's programs.\n");
}

static int kcc_main(void) {
    int argc = kos_argc();
    const char* srcs[16]; int nsrc = 0;
    const char* out = 0;
    int verbose = 0, project = 0;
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
    if (!resolve_path(cwd, out, absout)) {
        ostr("kcc: output path too long or outside project\n"); oflush(); return 1;
    }
    out = absout;
    if (is_bin_path(out)) {
        ostr("kcc: will not write into /bin: it holds the system's programs. Use -o to pick another place.\n");
        oflush(); return 1;
    }

    /* the runtime first, then the user's files */
    SrcFile* rt = &g_files[g_nfiles++];
    k_memcpy(rt->name, "<kcc runtime>", 14);
#ifdef KOS_KCC_USER_COMPILER
    rt->buf = user_prelude;
    rt->len = (int)sizeof(user_prelude) - 1;
#else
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
        tokenize_file(f);
    }
    Tok* eof = &g_toks[g_ntoks];
    k_memset(eof, 0, sizeof(*eof)); eof->kind = T_EOF; eof->file = g_nfiles - 1;
    eof->line = g_ntoks ? g_toks[g_ntoks - 1].line : 1;

    g_exit_sp = new_sym(S_VAR, intern_c("__kcc_exit_sp"), ty_int);
    g_globals[g_nglobals++] = g_exit_sp;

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
    Sym* write = find_sym(intern_c("__kcc_console_write"));
    if (!write || write->kind != S_FUNC || write->defined) {
        ostr("kcc: reserved runtime symbol __kcc_console_write\n"); oflush(); return 1;
    }
    write->defined = 1;
    write->offset = g_clen;
    e1(0x53);                                  /* preserve ebx */
    e3(0x8B, 0x4C, 0x24); e1(8);               /* ecx = address */
    e3(0x8B, 0x54, 0x24); e1(12);              /* edx = count */
    e1(0xBB); e4(KOS_SC_STDOUT);
    e1(0xB8); e4(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE));
    e2(0xCD, KOS_SC_VECTOR); e1(0x5B); e1(0xC3);
    const int entry = g_clen;
    e2(0x31, 0xED);                            /* clear ebp */
    e3(0x8B, 0x0C, 0x24);                      /* ecx = argc */
    e3(0x8D, 0x54, 0x24); e1(4);               /* edx = argv */
    e3(0x83, 0xE4, 0xF0); e3(0x83, 0xEC, 8);
    e1(0x52); e1(0x51);
    e1(0xE8); add_fix(SEC_CODE, F_REL, g_clen, mainf, 0, 0); e4(0);
#else
    Sym* start = find_sym(intern_c("__kcc_start"));
    /* entry: save callee-saved registers and the stack (for exit), run main */
    int entry = g_clen;
    e1(0x55); e2(0x89, 0xE5); e1(0x53); e1(0x56); e1(0x57);
    e2(0x89, 0x25); e_abs(g_exit_sp, 0, 0);       /* mov [exit_sp], esp */
    e1(0xE8); add_fix(SEC_CODE, F_REL, g_clen, start, 0, 0); e4(0);
#endif
    gen_exit_stub();

    int size = link_program(entry);
    if (size < 0) { oflush(); return 1; }
    int w = kos_writefile((const int8_t*)out, g_out, (uint32_t)size, 0);
    if (w != size) {
        ostr("kcc: cannot write "); ostr(out);
        if (w == -2) ostr(" (/bin holds the system's programs)");
        ochar('\n'); oflush(); return 1;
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
static u8 g_stack[96 * 1024] __attribute__((aligned(16)));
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
