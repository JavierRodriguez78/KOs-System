// ide: a full-screen editor to write, compile (kcc) and run C programs.
//
// Usage: ide [FILE.c | PROJECT.kcc]
//
// The screen is a cell buffer handed to the terminal in one call
// (kos_term_screen), so it works in the desktop terminal and in text mode.
// Compiling and running use the run call of the API: the program started
// gets its own memory and the editor comes back as it was when it ends.
//
// Keys:
//   F1 help      F2 / Ctrl+S save    F3 / Ctrl+O open     F5 compile
//   F6 arguments for F9              F8 next error        F9 compile and run
//   F10 / Ctrl+Q quit                Esc close the output panel
//   Ctrl+F find  F7 / Ctrl+N find next   Ctrl+G go to line   Ctrl+Z undo
//   Ctrl+K cut line (repeat to add lines)   Ctrl+U paste

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>
#include <lib/libc/keys.h>
#include <lib/libc/net.h>
#include <kos/kcc_project.h>

#ifdef KOS_PROTECTED_TEXT_IDE
extern const char* text_ide_home(void);
extern int32_t text_ide_resolve(const char*, int32_t, char*);
extern int32_t text_ide_read_at(const int8_t*, uint32_t, uint8_t*, uint32_t, uint32_t*);
extern int32_t text_ide_write(const int8_t*, const uint8_t*, uint32_t, int32_t);
extern int32_t text_ide_create(const kos_kcc_project_settings_t*, char*, char*);
extern int32_t text_ide_plan(const char*, kos_kcc_project_plan_t*, char*);
extern int32_t text_ide_run(const int8_t*, int8_t*, uint32_t, int32_t*);
extern void text_ide_sleep(uint32_t);
extern void text_ide_screen(const uint16_t*, uint32_t, uint32_t);
static void text_ide_size(uint32_t* cols, uint32_t* rows) { *cols = 80; *rows = 25; }
#define kos_readfile_at text_ide_read_at
#define kos_writefile text_ide_write
#define kos_kcc_project_create text_ide_create
#define kos_kcc_project_plan text_ide_plan
#define kos_run text_ide_run
#define kos_sleep_ms text_ide_sleep
#define kos_term_screen text_ide_screen
#define kos_term_size text_ide_size
#endif

// ---------------------------------------------------------------- colours

enum {
    BLACK = 0, BLUE = 1, GREEN = 2, CYAN = 3, RED = 4, MAGENTA = 5, BROWN = 6, GRAY = 7,
    DGRAY = 8, LBLUE = 9, LGREEN = 10, LCYAN = 11, LRED = 12, LMAGENTA = 13, YELLOW = 14, WHITE = 15
};
#define A(fg, bg) ((uint8_t)(((bg) << 4) | (fg)))

#define AT_TEXT     A(WHITE, BLUE)
#define AT_KEYWORD  A(YELLOW, BLUE)
#define AT_TYPE     A(LGREEN, BLUE)
#define AT_STRING   A(LCYAN, BLUE)
#define AT_NUMBER   A(LMAGENTA, BLUE)
#define AT_COMMENT  A(GRAY, BLUE)
#define AT_PREPROC  A(LRED, BLUE)
#define AT_GUTTER   A(LCYAN, BLUE)
#define AT_GUTTER_ERR A(WHITE, RED)
#define AT_CURSOR   A(BLACK, CYAN)
#define AT_FOUND    A(BLACK, BROWN)
#define AT_TITLE    A(BLACK, CYAN)
#define AT_TITLE_HI A(WHITE, CYAN)
#define AT_FKEY     A(WHITE, BLACK)
#define AT_FLABEL   A(BLACK, CYAN)
#define AT_MSG      A(YELLOW, BLACK)
#define AT_PANEL    A(GRAY, BLACK)
#define AT_PANEL_HI A(BLACK, GRAY)
#define AT_OK       A(BLACK, GREEN)
#define AT_FAIL     A(WHITE, RED)
#define AT_BOX      A(BLACK, GRAY)
#define AT_BOX_KEY  A(BLUE, GRAY)

// ---------------------------------------------------------------- screen

#define MAXW 160
#define MAXH 64
static uint16_t scr[MAXW * MAXH];
static uint32_t W = 80, H = 25;

static void put(uint32_t x, uint32_t y, char c, uint8_t a) {
    if (x < W && y < H) scr[y * W + x] = (uint16_t)(((uint16_t)a << 8) | (uint8_t)c);
}
static void fill(uint32_t x, uint32_t y, uint32_t w, char c, uint8_t a) {
    for (uint32_t i = 0; i < w; ++i) put(x + i, y, c, a);
}
// Writes up to max characters; returns the column after the text.
static uint32_t text(uint32_t x, uint32_t y, const char* s, uint8_t a, uint32_t max) {
    for (uint32_t i = 0; s && s[i] && i < max; ++i) put(x++, y, s[i], a);
    return x;
}

static void utoa10(uint32_t v, char* out) {
    char t[12]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; ++i) out[i] = t[n - 1 - i];
    out[n] = 0;
}
static void sappend(char* dst, uint32_t size, const char* src) {
    uint32_t n = (uint32_t)strlen(dst);
    while (*src && n + 1 < size) dst[n++] = *src++;
    dst[n] = 0;
}
static void scopy(char* dst, uint32_t size, const char* src) { dst[0] = 0; sappend(dst, size, src); }

// ---------------------------------------------------------------- text buffer

#define TEXT_MAX (240 * 1024)
#define MAXLINES 16384
static char txt[TEXT_MAX];
static int tlen = 0;
static int ls[MAXLINES + 1];      // start offset of each line
static int nl = 1;
static int cur = 0;               // cursor offset
static int want_col = -1;         // column kept while moving up/down
static int top_line = 0, left_col = 0;
static int modified = 0;
static uint32_t edit_gen = 0;     // bumps on every change

static void reindex(void) {
    nl = 0;
    ls[nl++] = 0;
    for (int i = 0; i < tlen && nl < MAXLINES; ++i)
        if (txt[i] == '\n') ls[nl++] = i + 1;
    ls[nl] = tlen + 1;
}
static int line_of(int pos) {
    int lo = 0, hi = nl - 1;
    while (lo < hi) { int mid = (lo + hi + 1) / 2; if (ls[mid] <= pos) lo = mid; else hi = mid - 1; }
    return lo;
}
static int line_end(int l) { return (l + 1 < nl) ? ls[l + 1] - 1 : tlen; }
static int line_len(int l) { return line_end(l) - ls[l]; }

// ---------------------------------------------------------------- undo

typedef struct { int ins, pos, len, off; } Undo;
#define MAXUNDO 4096
static Undo undo[MAXUNDO];
static int nundo = 0;
static char upool[128 * 1024];
static int upool_used = 0;

static void record(int ins, int pos, const char* s, int n) {
    if (n <= 0) return;
    if (nundo && ins && n == 1 && s[0] != '\n') {
        Undo* u = &undo[nundo - 1];
        if (u->ins && u->pos + u->len == pos && u->off + u->len == upool_used &&
            upool_used < (int)sizeof(upool)) {
            upool[upool_used++] = s[0]; u->len++;
            return;
        }
    }
    if (n > (int)sizeof(upool)) { nundo = 0; upool_used = 0; return; }
    if (nundo == MAXUNDO || upool_used + n > (int)sizeof(upool)) { nundo = 0; upool_used = 0; }
    undo[nundo].ins = ins; undo[nundo].pos = pos; undo[nundo].len = n; undo[nundo].off = upool_used;
    memcpy(upool + upool_used, s, (size_t)n);
    upool_used += n;
    ++nundo;
}

static char message[160];
static uint8_t message_attr = AT_MSG;
static void say(const char* m, uint8_t a) { scopy(message, sizeof(message), m); message_attr = a; }

static int ins(int pos, const char* s, int n, int rec) {
    if (n <= 0) return 0;
    if (tlen + n > TEXT_MAX) { say("The file is too big for the editor", AT_FAIL); return 0; }
    memmove(txt + pos + n, txt + pos, (size_t)(tlen - pos));
    memcpy(txt + pos, s, (size_t)n);
    tlen += n;
    if (rec) record(1, pos, s, n);
    modified = 1; ++edit_gen;
    reindex();
    return 1;
}
static void del(int pos, int n, int rec) {
    if (pos < 0 || n <= 0 || pos + n > tlen) return;
    if (rec) record(0, pos, txt + pos, n);
    memmove(txt + pos, txt + pos + n, (size_t)(tlen - pos - n));
    tlen -= n;
    modified = 1; ++edit_gen;
    reindex();
}

static void do_undo(void) {
    if (!nundo) { say("Nothing to undo", AT_MSG); return; }
    Undo u = undo[--nundo];
    if (u.ins) { del(u.pos, u.len, 0); cur = u.pos; }
    else { ins(u.pos, upool + u.off, u.len, 0); cur = u.pos + u.len; }
    upool_used = u.off;
    want_col = -1;
}

// ---------------------------------------------------------------- files

static char fname[128];
static char out_name[136];
static char run_args[96];
static char project_manifest[128];
static kos_kcc_project_plan_t active_project;
static uint32_t built_gen = 0xFFFFFFFFu;

static void set_text(const char* s, int n) {
    tlen = 0;
    for (int i = 0; i < n && tlen < TEXT_MAX - 4; ++i) {
        char c = s[i];
        if (c == '\r') continue;
        if (c == '\t') {          // tabs become spaces (tab stops of 4)
            int col = 0, j = tlen;
            while (j > 0 && txt[j - 1] != '\n') { --j; ++col; }
            do { txt[tlen++] = ' '; ++col; } while ((col & 3) && tlen < TEXT_MAX - 4);
            continue;
        }
        txt[tlen++] = c;
    }
    reindex();
    cur = 0; want_col = -1; top_line = 0; left_col = 0;
    nundo = 0; upool_used = 0;
    modified = 0; ++edit_gen;
}

static uint8_t iobuf[TEXT_MAX];

#ifdef KOS_PROTECTED_TEXT_IDE
static int read_project_source(const char* path);
#endif
static void load(const char* name) {
#ifdef KOS_PROTECTED_TEXT_IDE
    char path[128];
    if (text_ide_resolve(name, 0, path) != 0) { say("Source access denied", AT_FAIL); return; }
    if (!read_project_source(path)) return;
    project_manifest[0] = 0;
    say("", AT_MSG);
#else
    project_manifest[0] = 0;
    scopy(fname, sizeof(fname), name);
    int32_t n = kos_readfile((const int8_t*)fname, iobuf, sizeof(iobuf));
    if (n < 0) { set_text("", 0); say("New file", AT_MSG); return; }
    set_text((const char*)iobuf, n);
    if (n >= (int32_t)sizeof(iobuf)) say("The file was cut: it is too big for the editor", AT_FAIL);
    else say("", AT_MSG);
#endif
}

static int prompt(const char* label, char* buf, uint32_t size);

static int is_project(const char* name) {
    uint32_t n = (uint32_t)strlen(name);
    if (n < 5 || name[n - 4] != '.') return 0;
    return (name[n - 3] == 'k' || name[n - 3] == 'K') &&
           (name[n - 2] == 'c' || name[n - 2] == 'C') &&
           (name[n - 1] == 'c' || name[n - 1] == 'C');
}

static int read_project_source(const char* path) {
    uint32_t size = 0;
    const int32_t n = kos_readfile_at((const int8_t*)path, 0, iobuf, sizeof(iobuf), &size);
    if (n < 0 || (uint32_t)n != size || size >= sizeof(iobuf) - 4) {
        say("Cannot open the source or it is too large", AT_FAIL); return 0;
    }
    // A project entry is text. Reject it before changing the current document.
    uint32_t expanded = 0, col = 0, lines = 1;
    for (uint32_t i = 0; i < size; ++i) {
        const uint8_t c = iobuf[i];
        if (c == '\r') continue;
        if (c == '\n') { ++expanded; ++lines; col = 0; }
        else if (c == '\t') { const uint32_t k = 4 - (col & 3); expanded += k; col += k; }
        else {
            if (c < 32 || c == 127) { say("Source file is not text", AT_FAIL); return 0; }
            ++expanded; ++col;
        }
        if (expanded >= sizeof(txt) - 4 || lines > MAXLINES) {
            say("Source file exceeds editor limits", AT_FAIL); return 0;
        }
    }
    scopy(fname, sizeof(fname), path);
    set_text((const char*)iobuf, n);
    return 1;
}

static int open_project(const char* name) {
    char absolute[128] = "", error[128] = "";
    if (!name[0]) return 0;
    if (name[0] != '/') {
        const char* cwd = (const char*)kos_cwd();
        const uint32_t len = cwd ? (uint32_t)strlen(cwd) : 0;
        if (len + 1u + strlen(name) >= sizeof(absolute)) {
            say("Project path is too long", AT_FAIL); return 0;
        }
        scopy(absolute, sizeof(absolute), len ? cwd : "/");
        if (absolute[strlen(absolute) - 1] != '/') sappend(absolute, sizeof(absolute), "/");
        if (name[0] == '.' && name[1] == '/') name += 2;
    } else if (strlen(name) >= sizeof(absolute)) {
        say("Project path is too long", AT_FAIL); return 0;
    }
    sappend(absolute, sizeof(absolute), name);

    kos_kcc_project_plan_t plan;
    if (kos_kcc_project_plan(absolute, &plan, error) != 0) {
        say(error[0] ? error : "Project support needs a newer KOs kernel", AT_FAIL);
        return 0;
    }
    if (!read_project_source(plan.entry)) return 0;
    scopy(project_manifest, sizeof(project_manifest), absolute);
    active_project = plan;
    built_gen = 0xFFFFFFFFu;
    say("Project opened (entry loaded)", AT_MSG);
    return 1;
}

static int save(void) {
    if (!fname[0]) {
        char name[128] = "";
        if (!prompt("Save as: ", name, sizeof(name)) || !name[0]) return 0;
        scopy(fname, sizeof(fname), name);
    }
    int32_t r = kos_writefile((const int8_t*)fname, (const uint8_t*)txt, (uint32_t)tlen, 0);
#ifdef KOS_PROTECTED_TEXT_IDE
    if (r < 0) { say("Cannot save outside your own directory or to a read-only file", AT_FAIL); return 0; }
#else
    if (r == -2) { say("Cannot save in /bin: it holds the system's programs", AT_FAIL); return 0; }
#endif
    if (r < 0 || (tlen && r != tlen)) { say("Could not save the file", AT_FAIL); return 0; }
    modified = 0;
    char m[160] = "Saved "; sappend(m, sizeof(m), fname);
    say(m, AT_MSG);
    return 1;
}

#ifndef KOS_PROTECTED_TEXT_IDE
// hola.c -> hola.elf (base name cut to 8 characters, as FAT names are 8.3)
static void make_out_name(void) {
    const char* base = fname;
    for (const char* p = fname; *p; ++p) if (*p == '/') base = p + 1;
    uint32_t dirlen = (uint32_t)(base - fname);
    uint32_t o = 0;
    for (uint32_t i = 0; i < dirlen && o < sizeof(out_name) - 14; ++i) out_name[o++] = fname[i];
    for (uint32_t i = 0; base[i] && base[i] != '.' && i < 8; ++i) out_name[o++] = base[i];
    out_name[o] = 0;
    sappend(out_name, sizeof(out_name), ".elf");
}

#endif

// ---------------------------------------------------------------- output panel

#define OUT_MAX (16 * 1024)
static char out[OUT_MAX];
static int out_len = 0;
static int out_ls[512];
static int out_nl = 0;
static int panel_open = 0;
static int panel_ok = 0;
static int panel_top = 0;
static int panel_sel = -1;        // output line of the selected diagnostic
static char panel_title[96];

typedef struct { int line, col, out_line; char path[128]; } Diag;
static Diag diags[64];
static int ndiags = 0, diag_cur = -1;
static int err_line = -1;         // source line with an error (red gutter)

static void index_output(void) {
    out_nl = 0;
    if (!out_len) return;
    out_ls[out_nl++] = 0;
    for (int i = 0; i < out_len && out_nl < 511; ++i)
        if (out[i] == '\n' && i + 1 < out_len) out_ls[out_nl++] = i + 1;
}
static int out_line_len(int l) {
    int s = out_ls[l], e = s;
    while (e < out_len && out[e] != '\n') ++e;
    return e - s;
}

// "FILE:LINE: error: ..." followed by the source line and a "^" line
static int may_discard(void);

static int diag_path_allowed(const char* path) {
    if (!strcmp(path, fname)) return 1;
    if (!project_manifest[0] || path[0] != '/') return 0;
    const char* root = active_project.build_cwd;
    const size_t n = strlen(root);
    if (!n || strncmp(path, root, n)) return 0;
    if (n != 1 && path[n] != '/') return 0;
    const char* p = path + n + (n != 1);
    while (*p) {
        const char* part = p;
        while (*p && *p != '/') {
            if ((unsigned char)*p < 32 || *p == 127 || *p == '\\') return 0;
            ++p;
        }
        const int len = p - part;
        if (!len || (len == 1 && part[0] == '.') ||
            (len == 2 && part[0] == '.' && part[1] == '.')) return 0;
        if (*p) ++p;
    }
    const size_t length = strlen(path);
    if (length < 3 || path[length - 2] != '.') return 0;
    const char ext = path[length - 1];
    return ext == 'c' || ext == 'C' || ext == 'h' || ext == 'H';
}

static void parse_diags(void) {
    ndiags = 0; diag_cur = -1; err_line = -1;
    for (int l = 0; l < out_nl && ndiags < 64; ++l) {
        const char* s = out + out_ls[l];
        int n = out_line_len(l);
        int flen = 0;
        while (flen < n && s[flen] != ':') ++flen;
        if (!flen || flen >= (int)sizeof(diags[ndiags].path) || n <= flen + 2) continue;
        char path[128];
        for (int j = 0; j < flen; ++j) path[j] = s[j];
        path[flen] = 0;
        if (!diag_path_allowed(path)) continue;
        int i = flen + 1, line = 0;
        if (s[i] < '0' || s[i] > '9') continue;
        while (i < n && s[i] >= '0' && s[i] <= '9') {
            if (line < 100000) line = line * 10 + (s[i] - '0');
            ++i;
        }
        if (i >= n || s[i] != ':') continue;
        int col = 0;
        if (l + 2 < out_nl) {          // the caret line, after the source line
            const char* c = out + out_ls[l + 2];
            int cn = out_line_len(l + 2), k = 0;
            while (k < cn && c[k] == ' ') ++k;
            if (k < cn && c[k] == '^') col = k - 2 < 0 ? 0 : k - 2;
        }
        diags[ndiags].line = line > 0 ? line - 1 : 0;
        diags[ndiags].col = col;
        diags[ndiags].out_line = l;
        scopy(diags[ndiags].path, sizeof(diags[ndiags].path), path);
        ++ndiags;
    }
    for (int d = 0; d < ndiags; ++d) {
        const char* s = out + out_ls[diags[d].out_line];
        if (!strcmp(diags[d].path, fname) && strstr(s, ": error:") &&
            strstr(s, ": error:") < s + out_line_len(diags[d].out_line)) {
            err_line = diags[d].line; break;
        }
    }
}

static void goto_line_col(int line, int col) {
    if (line >= nl) line = nl - 1;
    if (line < 0) line = 0;
    if (col > line_len(line)) col = line_len(line);
    cur = ls[line] + col;
    want_col = -1;
}

static void next_diag(int allow_open) {
    if (!ndiags) { say("No errors", AT_MSG); return; }
    diag_cur = (diag_cur + 1) % ndiags;
    if (strcmp(diags[diag_cur].path, fname)) {
        if (!allow_open) { diag_cur = -1; return; }
        if (!may_discard() || !read_project_source(diags[diag_cur].path)) return;
    }
    err_line = diags[diag_cur].line;
    goto_line_col(diags[diag_cur].line, diags[diag_cur].col);
    panel_open = 1;
    panel_sel = diags[diag_cur].out_line;
}

// ---------------------------------------------------------------- syntax colours

static const char* const kKeywords[] = {
    "if", "else", "while", "for", "do", "switch", "case", "default", "break", "continue",
    "return", "goto", "sizeof", "typedef", "struct", "union", "enum", "static", "extern",
    "const", "volatile", "register", "auto", "inline", "NULL", "true", "false", 0
};
static const char* const kTypes[] = {
    "int", "char", "short", "long", "void", "unsigned", "signed", "float", "double",
    "size_t", "FILE", "bool", "uint8_t", "uint16_t", "uint32_t", "int8_t", "int16_t",
    "int32_t", "va_list", 0
};
static int in_list(const char* const* list, const char* s, int n) {
    for (int i = 0; list[i]; ++i)
        if ((int)strlen(list[i]) == n && strncmp(list[i], s, (size_t)n) == 0) return 1;
    return 0;
}
static int ident_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

#define LINE_ATTR 2048
static uint8_t lattr[LINE_ATTR];

// Colours one line into lattr (if given); returns whether a /* comment is
// still open at its end.
static int colour_line(const char* s, int n, int in_comment, uint8_t* at) {
    int i = 0, first = 0;
    while (first < n && s[first] == ' ') ++first;
    int preproc = !in_comment && first < n && s[first] == '#';
    while (i < n) {
        uint8_t a = preproc ? AT_PREPROC : AT_TEXT;
        int start = i;
        if (in_comment) {
            while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) ++i;
            if (i < n) { i += 2; in_comment = 0; }
            a = AT_COMMENT;
        } else if (s[i] == '/' && i + 1 < n && s[i + 1] == '/') {
            i = n; a = AT_COMMENT;
        } else if (s[i] == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2; in_comment = 1;
            while (i < n && !(s[i] == '*' && i + 1 < n && s[i + 1] == '/')) ++i;
            if (i < n) { i += 2; in_comment = 0; }
            a = AT_COMMENT;
        } else if (s[i] == '"' || s[i] == '\'') {
            char q = s[i++];
            while (i < n && s[i] != q) { if (s[i] == '\\') ++i; ++i; }
            if (i < n) ++i;
            if (i > n) i = n;
            a = AT_STRING;
        } else if (s[i] >= '0' && s[i] <= '9') {
            while (i < n && (ident_char(s[i]) || s[i] == '.')) ++i;
            if (!preproc) a = AT_NUMBER;
        } else if (ident_char(s[i])) {
            while (i < n && ident_char(s[i])) ++i;
            if (!preproc) {
                if (in_list(kKeywords, s + start, i - start)) a = AT_KEYWORD;
                else if (in_list(kTypes, s + start, i - start)) a = AT_TYPE;
            }
        } else {
            ++i;
        }
        if (at) for (int k = start; k < i && k < LINE_ATTR; ++k) at[k] = a;
    }
    return in_comment;
}

// ---------------------------------------------------------------- drawing

static char prompt_label[48];
static char* prompt_buf = 0;
static int show_help = 0;
static char find_text[64];
static int find_len_hl = 0;       // length of the match to highlight at cur

static int digits(int v) { int d = 1; while (v >= 10) { v /= 10; ++d; } return d; }

static void draw_help(void) {
    static const char* const lines[] = {
        "KOs IDE - write, compile and run C programs",
        "",
        "F1          this help",
        "F2  Ctrl+S  save                F3  Ctrl+O  open file or project",
        "F4          actions and New Project (keyboard menu)",
        "F5          compile with kcc    F9          compile and run",
        "F6          arguments for F9    F8          go to the next error",
        "Ctrl+F      find                F7  Ctrl+N  find next",
        "Ctrl+G      go to a line        Ctrl+Z      undo",
        "Ctrl+K      cut the line        Ctrl+U      paste",
        "Esc         close the output    F10 Ctrl+Q  quit",
        "",
        "Programs are written next to the source (hola.c -> hola.elf),",
        "never in /bin: that folder holds the system's programs.",
        "",
        "Press any key to go back to the editor.",
        0
    };
    uint32_t bw = 70, bh = 0;
    while (lines[bh]) ++bh;
    bh += 2;
    if (bw > W - 2) bw = W - 2;
    uint32_t x0 = (W - bw) / 2, y0 = H > bh ? (H - bh) / 2 : 0;
    for (uint32_t y = 0; y < bh; ++y) fill(x0, y0 + y, bw, ' ', AT_BOX);
    for (uint32_t i = 0; lines[i]; ++i)
        text(x0 + 2, y0 + 1 + i, lines[i], i == 0 ? AT_BOX_KEY : AT_BOX, bw - 4);
}

static void render(void) {
    kos_term_size(&W, &H);
    if (W > MAXW) W = MAXW;
    if (H > MAXH) H = MAXH;
    if (W < 20 || H < 8) return;

    // Layout: title, editor, output panel, key bar
    int prow = 0;
    if (panel_open && out_nl) {
        prow = out_nl + 1;
        if (prow > 9) prow = 9;
        if (prow > (int)H - 6) prow = (int)H - 6;
        if (prow < 2) prow = 0;
    }
    int erows = (int)H - 2 - prow;
    int gw = digits(nl) + 2; if (gw < 5) gw = 5;
    int ew = (int)W - gw;

    // Keep the cursor visible
    int cl = line_of(cur), cc = cur - ls[cl];
    if (cl < top_line) top_line = cl;
    if (cl >= top_line + erows) top_line = cl - erows + 1;
    if (cc < left_col) left_col = cc;
    if (cc >= left_col + ew) left_col = cc - ew + 1;

    // Title bar
    fill(0, 0, W, ' ', AT_TITLE);
    uint32_t x = text(1, 0, "KOs IDE", AT_TITLE_HI, W);
    x = text(x + 2, 0, fname[0] ? fname : "(untitled)", AT_TITLE, W - x - 20);
    if (modified) text(x, 0, " *", AT_TITLE_HI, 2);
    char pos[48] = "Ln ", num[12];
    utoa10((uint32_t)cl + 1, num); sappend(pos, sizeof(pos), num);
    sappend(pos, sizeof(pos), "/");
    utoa10((uint32_t)nl, num); sappend(pos, sizeof(pos), num);
    sappend(pos, sizeof(pos), "  Col ");
    utoa10((uint32_t)cc + 1, num); sappend(pos, sizeof(pos), num);
    text(W - (uint32_t)strlen(pos) - 1, 0, pos, AT_TITLE, 40);

    // Comment state at the first visible line
    int in_comment = 0;
    for (int l = 0; l < top_line && l < nl; ++l)
        in_comment = colour_line(txt + ls[l], line_len(l), in_comment, 0);

    for (int r = 0; r < erows; ++r) {
        int l = top_line + r;
        uint32_t y = 1 + (uint32_t)r;
        fill(0, y, W, ' ', AT_TEXT);
        if (l >= nl) { put(gw - 2, y, '~', AT_COMMENT); continue; }
        char ln[12]; utoa10((uint32_t)l + 1, ln);
        uint8_t ga = (l == err_line) ? AT_GUTTER_ERR : AT_GUTTER;
        fill(0, y, (uint32_t)gw - 1, ' ', ga);
        text((uint32_t)(gw - 1 - (int)strlen(ln)), y, ln, ga, 12);
        int n = line_len(l);
        const char* s = txt + ls[l];
        int colour_n = n < LINE_ATTR ? n : LINE_ATTR;
        in_comment = colour_line(s, colour_n, in_comment, lattr);
        for (int c = left_col; c < n && c - left_col < ew; ++c) {
            uint8_t a = c < LINE_ATTR ? lattr[c] : AT_TEXT;
            if (find_len_hl && ls[l] + c >= cur && ls[l] + c < cur + find_len_hl) a = AT_FOUND;
            char ch = s[c];
            if ((unsigned char)ch < 32) ch = '?';
            put((uint32_t)(gw + c - left_col), y, ch, a);
        }
    }
    // Cursor: the cell under it in reverse colours
    if (!prompt_buf) {
        uint32_t cx = (uint32_t)(gw + cc - left_col), cy = 1 + (uint32_t)(cl - top_line);
        if (cx < W && cy < H) {
            uint16_t cell = scr[cy * W + cx];
            scr[cy * W + cx] = (uint16_t)(((uint16_t)AT_CURSOR << 8) | (cell & 0xFF));
        }
    }

    // Output panel
    if (prow) {
        uint32_t py = 1 + (uint32_t)erows;
        if (panel_sel >= 0) {
            if (panel_sel < panel_top) panel_top = panel_sel;
            if (panel_sel >= panel_top + prow - 1) panel_top = panel_sel - (prow - 2);
        }
        if (panel_top > out_nl - (prow - 1)) panel_top = out_nl - (prow - 1);
        if (panel_top < 0) panel_top = 0;
        fill(0, py, W, ' ', panel_ok ? AT_OK : AT_FAIL);
        text(1, py, panel_title, panel_ok ? AT_OK : AT_FAIL, W - 2);
        const char* hint = ndiags ? "F8 next error  Esc close" : "Esc close";
        text(W - (uint32_t)strlen(hint) - 1, py, hint, panel_ok ? AT_OK : AT_FAIL, W);
        for (int r = 0; r < prow - 1; ++r) {
            int l = panel_top + r;
            uint32_t y = py + 1 + (uint32_t)r;
            uint8_t a = (l == panel_sel) ? AT_PANEL_HI : AT_PANEL;
            fill(0, y, W, ' ', a);
            if (l >= out_nl) continue;
            const char* s = out + out_ls[l];
            int n = out_line_len(l);
            for (int c = 0; c < n && c + 1 < (int)W; ++c) {
                char ch = s[c] == '\t' ? ' ' : s[c];
                if ((unsigned char)ch < 32) ch = ' ';
                put(1 + (uint32_t)c, y, ch, a);
            }
        }
    }

    // Bottom row: a prompt, a message or the keys
    uint32_t by = H - 1;
    fill(0, by, W, ' ', AT_FKEY);
    if (prompt_buf) {
        uint32_t px = text(0, by, prompt_label, AT_MSG, W);
        px = text(px, by, prompt_buf, AT_FKEY, W - px - 1);
        put(px, by, ' ', AT_CURSOR);
    } else if (message[0]) {
        text(1, by, message, message_attr, W - 2);
    } else {
        static const char* const keys[] = {
            "1", "Help", "2", "Save", "3", "Open", "4", "Menu", "5", "Compile", "6", "Args",
            "8", "Error", "9", "Run", "10", "Quit", 0
        };
        uint32_t kx = 0;
        for (int i = 0; keys[i] && kx < W; i += 2) {
            kx = text(kx, by, "F", AT_FKEY, W - kx);
            kx = text(kx, by, keys[i], AT_FKEY, W - kx);
            kx = text(kx, by, keys[i + 1], AT_FLABEL, W - kx);
            ++kx;
        }
        if (kx + 30 < W) text(kx + 1, by, "^F Find ^G Line ^Z Undo", AT_FKEY, W - kx - 1);
    }
    if (show_help) draw_help();
    kos_term_screen(scr, W, H);
}

// ---------------------------------------------------------------- input

// Waits for a key; returns 0 when the terminal changed size (redraw).
static int8_t getkey(void) {
    uint32_t w0 = W, h0 = H, tick = 0;
    for (;;) {
        int8_t c;
        if (kos_key_poll(&c)) return c;
        kos_sleep_ms(15);
        if (++tick % 16 == 0) {
            uint32_t w, h;
            kos_term_size(&w, &h);
            if (w > MAXW) w = MAXW;
            if (h > MAXH) h = MAXH;
            if (w != w0 || h != h0) return 0;
        }
    }
}

// One-line question on the key bar; returns 1 on Enter, 0 on Esc.
static int prompt(const char* label, char* buf, uint32_t size) {
    scopy(prompt_label, sizeof(prompt_label), label);
    prompt_buf = buf;
    int result = 0;
    for (;;) {
        render();
        int8_t c = getkey();
        uint32_t n = (uint32_t)strlen(buf);
        if (c == '\n' || c == '\r') { result = 1; break; }
        if (c == KOS_KEY_ESC || c == 3) break;
        if (c == 8 || c == 127) { if (n) buf[n - 1] = 0; continue; }
        if ((unsigned char)c >= 32 && (unsigned char)c < 127 && n + 1 < size) { buf[n] = c; buf[n + 1] = 0; }
    }
    prompt_buf = 0;
    return result;
}

static int ask_yes_no_cancel(const char* q) {
    char dummy[2] = "";
    scopy(prompt_label, sizeof(prompt_label), q);
    prompt_buf = dummy;
    int r = -1;
    while (r < 0) {
        render();
        int8_t c = getkey();
        if (c == 'y' || c == 'Y' || c == 's' || c == 'S') r = 1;
        else if (c == 'n' || c == 'N') r = 0;
        else if (c == KOS_KEY_ESC || c == 3) r = 2;
    }
    prompt_buf = 0;
    return r;   // 1 yes, 0 no, 2 cancel
}

// Unsaved changes: 1 = go on, 0 = stay
static int may_discard(void) {
    if (!modified) return 1;
    int r = ask_yes_no_cancel("Save the changes? (y/n, Esc cancels) ");
    if (r == 2) return 0;
    if (r == 1) return save();
    return 1;
}

// ---------------------------------------------------------------- compile and run

static int begin_project_command(const char* cwd, char saved[128]) {
    const char* prior = (const char*)kos_cwd();
    if (!prior || !prior[0] || strlen(prior) >= 128) {
        say("Cannot save the current folder", AT_FAIL); return 0;
    }
    scopy(saved, 128, prior);
    if (kos_chdir((const int8_t*)cwd) != 0) {
        say("Cannot enter the project folder", AT_FAIL); return 0;
    }
    return 1;
}

static int compile(void) {
    if ((modified || !fname[0]) && !save()) return 0;
    char cmd[320] = "kcc -o ";
    const int project = project_manifest[0] != 0;
    char previous_cwd[128];
    int changed_cwd = 0;
    if (project) {
        char error[128] = "";
        kos_kcc_project_plan_t refreshed;
        if (kos_kcc_project_plan(project_manifest, &refreshed, error) != 0) {
            say(error[0] ? error : "Cannot read project settings", AT_FAIL); return 0;
        }
        if (strcmp(refreshed.entry, active_project.entry) != 0) {
            say("Project entry changed; reopen the .kcc file", AT_FAIL); return 0;
        }
        active_project = refreshed;
        scopy(cmd, sizeof(cmd), active_project.compile);
        scopy(out_name, sizeof(out_name), active_project.output);
        if (!begin_project_command(active_project.build_cwd, previous_cwd)) return 0;
        changed_cwd = 1;
    } else {
#ifdef KOS_PROTECTED_TEXT_IDE
        char source[128], raw_output[128];
        if (text_ide_resolve(fname, 0, source) != 0) { say("Source access denied", AT_FAIL); return 0; }
        uint32_t n = (uint32_t)strlen(source), base = n;
        while (base && source[base - 1] != '/') --base;
        while (n > base && source[n - 1] != '.') --n;
        n = n > base ? n - 1 : (uint32_t)strlen(source);
        if (n + sizeof(".uelf") > sizeof(raw_output)) { say("Output path too long", AT_FAIL); return 0; }
        memcpy(raw_output, source, n);
        raw_output[n] = 0;
        sappend(raw_output, sizeof(raw_output), ".uelf");
        if (text_ide_resolve(raw_output, 1, out_name) != 0) {
            say("Copy the source to your own directory before building", AT_FAIL); return 0;
        }
        scopy(cmd, sizeof(cmd), "kcc-user --project -o \"");
        sappend(cmd, sizeof(cmd), out_name);
        sappend(cmd, sizeof(cmd), "\" \"./");
        sappend(cmd, sizeof(cmd), source + base);
        sappend(cmd, sizeof(cmd), "\"");
        // kcc-user requires relative source arguments inside the working directory.
        source[base > 1 ? base - 1 : 1] = 0;
        if (!begin_project_command(source, previous_cwd)) return 0;
        changed_cwd = 1;
#else
        make_out_name();
        sappend(cmd, sizeof(cmd), out_name);
        sappend(cmd, sizeof(cmd), " ");
        sappend(cmd, sizeof(cmd), fname);
#endif
    }
    say("Compiling...", AT_MSG);
    render();
    int32_t code = -1;
    out[0] = 0;
    int32_t r = kos_run((const int8_t*)cmd, (int8_t*)out, sizeof(out), &code);
    if (changed_cwd && kos_chdir((const int8_t*)previous_cwd) != 0) {
        say("Build returned but the previous folder no longer exists", AT_FAIL); return 0;
    }
    out_len = (int)strlen(out);
    if (r == -1) {
        scopy(out, sizeof(out), "kcc was not found in /bin\n");
        out_len = (int)strlen(out);
    }
    index_output();
    parse_diags();
    panel_open = 1; panel_top = 0; panel_sel = -1;
    panel_ok = (r == 0 && code == 0);
    say("", AT_MSG);
    if (panel_ok) {
        scopy(panel_title, sizeof(panel_title), "Build OK: ");
        sappend(panel_title, sizeof(panel_title), out_name);
        built_gen = edit_gen;
    } else {
        scopy(panel_title, sizeof(panel_title), "Build failed");
        built_gen = 0xFFFFFFFFu;
        if (ndiags) next_diag(0);
    }
    return panel_ok;
}

static void run_program(void) {
    const int project = project_manifest[0] != 0;
    if (project || built_gen != edit_gen || modified) {
        if (!compile()) return;
    }
    char cmd[320] = "", previous_cwd[128];
    int changed_cwd = 0;
    if (project) {
        scopy(cmd, sizeof(cmd), active_project.run);
        if (!begin_project_command(active_project.run_cwd, previous_cwd)) return;
        changed_cwd = 1;
    } else {
#ifdef KOS_PROTECTED_TEXT_IDE
        scopy(cmd, sizeof(cmd), "run-kcc-user \"");
        sappend(cmd, sizeof(cmd), out_name);
        sappend(cmd, sizeof(cmd), "\"");
        char folder[128];
        scopy(folder, sizeof(folder), out_name);
        uint32_t base = (uint32_t)strlen(folder);
        while (base && folder[base - 1] != '/') --base;
        folder[base > 1 ? base - 1 : 1] = 0;
        if (!begin_project_command(folder, previous_cwd)) return;
        changed_cwd = 1;
#else
        int has_slash = 0;
        for (const char* p = out_name; *p; ++p) if (*p == '/') has_slash = 1;
        if (!has_slash) scopy(cmd, sizeof(cmd), "./");
        sappend(cmd, sizeof(cmd), out_name);
#endif
        if (run_args[0]) { sappend(cmd, sizeof(cmd), " "); sappend(cmd, sizeof(cmd), run_args); }
    }

    kos_clear();
    int32_t code = -1;
    int32_t r = kos_run((const int8_t*)cmd, 0, 0, &code);
    if (changed_cwd && kos_chdir((const int8_t*)previous_cwd) != 0)
        say("The previous working folder no longer exists", AT_FAIL);
    char m[96];
    if (r < 0) scopy(m, sizeof(m), "\n[could not start the program]");
    else {
        scopy(m, sizeof(m), "\n[program finished with code ");
        char num[12];
        if (code < 0) { sappend(m, sizeof(m), "-"); utoa10((uint32_t)(-code), num); }
        else utoa10((uint32_t)code, num);
        sappend(m, sizeof(m), num);
        sappend(m, sizeof(m), "]");
    }
    sappend(m, sizeof(m), " Press any key to go back to the editor\n");
    kos_puts((const int8_t*)m);
    while (!getkey()) {}
}

// ---------------------------------------------------------------- editing commands

static char clip[16 * 1024];
static int clip_len = 0;
static int last_was_cut = 0;

static void cut_line(void) {
    int l = line_of(cur);
    int s = ls[l], e = (l + 1 < nl) ? ls[l + 1] : tlen;
    if (s == e) return;
    if (!last_was_cut) clip_len = 0;
    int n = e - s;
    if (clip_len + n > (int)sizeof(clip)) { say("Too much text to cut at once", AT_FAIL); return; }
    memcpy(clip + clip_len, txt + s, (size_t)n);
    clip_len += n;
    del(s, n, 1);
    cur = s; want_col = -1;
}

static void find_next(int from) {
    int n = (int)strlen(find_text);
    if (!n) return;
    for (int pass = 0; pass < 2; ++pass) {
        int start = pass ? 0 : from, end = pass ? from : tlen;
        for (int i = start; i + n <= tlen && i < end + n; ++i) {
            if (memcmp(txt + i, find_text, (size_t)n) == 0) {
                cur = i; want_col = -1; find_len_hl = n;
                if (pass) say("Search wrapped to the beginning", AT_MSG);
                return;
            }
        }
    }
    char m[100] = "Not found: "; sappend(m, sizeof(m), find_text);
    say(m, AT_FAIL);
}

static void insert_newline(void) {
    int l = line_of(cur);
    int indent = 0;
    while (ls[l] + indent < cur && txt[ls[l] + indent] == ' ') ++indent;
    int p = cur - 1;
    while (p >= ls[l] && txt[p] == ' ') --p;
    if (p >= ls[l] && txt[p] == '{') indent += 4;
    char buf[130];
    if (indent > 128) indent = 128;
    buf[0] = '\n';
    for (int i = 0; i < indent; ++i) buf[1 + i] = ' ';
    if (ins(cur, buf, indent + 1, 1)) cur += indent + 1;
}

static void insert_char(char c) {
    if (c == '}') {               // closing brace on a blank line: one level back
        int l = line_of(cur), blank = 1;
        for (int i = ls[l]; i < cur; ++i) if (txt[i] != ' ') blank = 0;
        int col = cur - ls[l];
        if (blank && col >= 4) { del(cur - 4, 4, 1); cur -= 4; }
    }
    if (ins(cur, &c, 1, 1)) ++cur;
}

// ---------------------------------------------------------------- main loop

static int handle_key(int8_t c);

static void new_project(void) {
    kos_kcc_project_settings_t fields = {0};
#ifdef KOS_PROTECTED_TEXT_IDE
    scopy(fields.parent, sizeof(fields.parent), text_ide_home());
    scopy(fields.output, sizeof(fields.output), "main.uelf");
#else
    scopy(fields.parent, sizeof(fields.parent), "/home");
    scopy(fields.output, sizeof(fields.output), "main.elf");
#endif
    if (!prompt("Project name/folder: ", fields.name, sizeof(fields.name)) || !fields.name[0] ||
        !prompt("Author (optional): ", fields.author, sizeof(fields.author)) ||
        !prompt("Parent (existing under /home): ", fields.parent, sizeof(fields.parent)) ||
        !prompt("Output ELF: ", fields.output, sizeof(fields.output))) return;
    if (ask_yes_no_cancel("Create project.kcc and main.c? y/n ") != 1 || !may_discard()) return;
    char error[128] = "", manifest[128] = "";
    if (kos_kcc_project_create(&fields, manifest, error) != 0) {
        say(error[0] ? error : "Project support needs a newer KOs kernel", AT_FAIL);
        return;
    }
    if (open_project(manifest)) {
        panel_open = 0; out_nl = 0; ndiags = 0; err_line = -1;
        say("Project created (main.c opened)", AT_MSG);
    }
}

static void action_menu(void) {
    static const char* labels[] = {"New project", "Open file or project", "Save", "Compile",
                                  "Run", "Find", "Cut line", "Paste"};
    static const int8_t shortcuts[] = {0, KOS_KEY_F3, KOS_KEY_F2, KOS_KEY_F5, KOS_KEY_F9, 6, 11, 21};
    enum { rows = sizeof(labels) / sizeof(*labels) };
    int selected = 0;
    for (;;) {
        render();
        if (W < 24 || H < rows + 5) { say("Enlarge the terminal to open the actions menu", AT_FAIL); return; }
        const uint32_t wide = W < 38 ? W - 2 : 36;
        const uint32_t x = (W - wide) / 2, y = (H - rows - 4) / 2;
        for (uint32_t i = 0; i < rows + 4; ++i) fill(x, y + i, wide, ' ', AT_BOX);
        text(x + 2, y + 1, "IDE actions", AT_BOX_KEY, wide - 4);
        for (int i = 0; i < rows; ++i) {
            const uint8_t attr = i == selected ? AT_TITLE : AT_BOX;
            fill(x + 1, y + 2 + i, wide - 2, ' ', attr);
            text(x + 2, y + 2 + i, labels[i], attr, wide - 4);
        }
        text(x + 2, y + rows + 2, "Arrows / Enter / Esc", AT_BOX_KEY, wide - 4);
        kos_term_screen(scr, W, H);
        const int8_t ch = getkey();
        if (ch == KOS_KEY_ESC || ch == KOS_KEY_F4 || ch == 3) return;
        if (ch == KOS_KEY_UP) selected = (selected + rows - 1) % rows;
        else if (ch == KOS_KEY_DOWN) selected = (selected + 1) % rows;
        else if (ch == 10 || ch == 13) {
            if (!selected) new_project();
            else handle_key(shortcuts[selected]);
            return;
        }
    }
}

static int handle_key(int8_t c) {
    int l = line_of(cur), col = cur - ls[l];
    int cut = 0;
    find_len_hl = 0;
    message[0] = 0;
    switch (c) {
    case 0: break;
    case KOS_KEY_UP:
    case KOS_KEY_DOWN:
    case KOS_KEY_PAGEUP:
    case KOS_KEY_PAGEDOWN: {
        if (want_col < 0) want_col = col;
        int step = (c == KOS_KEY_UP || c == KOS_KEY_DOWN) ? 1 : (int)H - 4;
        if (step < 1) step = 1;
        int nlin = (c == KOS_KEY_UP || c == KOS_KEY_PAGEUP) ? l - step : l + step;
        if (nlin < 0) nlin = 0;
        if (nlin >= nl) nlin = nl - 1;
        int nc = want_col < line_len(nlin) ? want_col : line_len(nlin);
        cur = ls[nlin] + nc;
        if (c == KOS_KEY_PAGEUP) top_line -= step;
        if (c == KOS_KEY_PAGEDOWN) top_line += step;
        if (top_line < 0) top_line = 0;
        if (top_line > nl - 1) top_line = nl - 1;
        return 1;
    }
    case KOS_KEY_LEFT:  if (cur > 0) --cur; want_col = -1; break;
    case KOS_KEY_RIGHT: if (cur < tlen) ++cur; want_col = -1; break;
    case KOS_KEY_HOME: {
        int first = 0;
        while (first < line_len(l) && txt[ls[l] + first] == ' ') ++first;
        cur = ls[l] + (col == first ? 0 : first);   // smart Home: text, then column 1
        want_col = -1;
        break;
    }
    case KOS_KEY_END: cur = line_end(l); want_col = -1; break;
    case 8: case 127:
        if (cur > 0) { del(cur - 1, 1, 1); --cur; }
        want_col = -1;
        break;
    case KOS_KEY_DELETE:
        if (cur < tlen) del(cur, 1, 1);
        want_col = -1;
        break;
    case '\n': case '\r': insert_newline(); want_col = -1; break;
    case '\t': {
        char sp[4] = {' ', ' ', ' ', ' '};
        int n = 4 - (col & 3);
        if (ins(cur, sp, n, 1)) cur += n;
        want_col = -1;
        break;
    }
    case KOS_KEY_F1: show_help = 1; render(); getkey(); show_help = 0; break;
    case KOS_KEY_F2: case 19 /* Ctrl+S */: save(); break;
    case KOS_KEY_F3: case 15 /* Ctrl+O */: {
        if (!may_discard()) break;
        char name[128] = "";
        if (prompt("Open: ", name, sizeof(name)) && name[0]) {
            if (is_project(name)) { if (!open_project(name)) break; }
            else load(name);
            panel_open = 0; out_nl = 0; ndiags = 0; err_line = -1; built_gen = 0xFFFFFFFFu;
        }
        break;
    }
    case KOS_KEY_F4: action_menu(); break;
    case KOS_KEY_F5: compile(); break;
    case KOS_KEY_F6:
        if (project_manifest[0]) say("Project arguments come from run.arg in the .kcc file", AT_MSG);
        else prompt("Arguments for F9: ", run_args, sizeof(run_args));
        break;
    case KOS_KEY_F8: next_diag(1); break;
    case KOS_KEY_F9: run_program(); break;
    case 6 /* Ctrl+F */:
        if (prompt("Find: ", find_text, sizeof(find_text))) find_next(cur);
        break;
    case KOS_KEY_F7: case 14 /* Ctrl+N */:
        if (!find_text[0]) { if (!prompt("Find: ", find_text, sizeof(find_text))) break; find_next(cur); }
        else find_next(cur + 1);
        break;
    case 7 /* Ctrl+G */: {
        char num[12] = "";
        if (prompt("Go to line: ", num, sizeof(num))) {
            int v = 0;
            for (int i = 0; num[i] >= '0' && num[i] <= '9'; ++i) v = v * 10 + (num[i] - '0');
            if (v > 0) goto_line_col(v - 1, 0);
        }
        break;
    }
    case 26 /* Ctrl+Z */: do_undo(); break;
    case 11 /* Ctrl+K */: cut_line(); cut = 1; break;
    case 21 /* Ctrl+U */:
        if (clip_len && ins(cur, clip, clip_len, 1)) cur += clip_len;
        want_col = -1;
        break;
    case KOS_KEY_ESC:
        if (panel_open) { panel_open = 0; panel_sel = -1; }
        break;
    case KOS_KEY_F10: case 17 /* Ctrl+Q */:
        if (may_discard()) return 0;
        break;
    default:
        if ((unsigned char)c >= 32 && (unsigned char)c < 127) { insert_char(c); want_col = -1; }
        break;
    }
    last_was_cut = cut;
    return 1;
}

#ifdef KOS_PROTECTED_TEXT_IDE
int kos_protected_ide_main(int32_t argc, const int8_t* const* argv) {
    fname[0] = out_name[0] = run_args[0] = project_manifest[0] = find_text[0] = message[0] = 0;
    built_gen = 0xFFFFFFFFu;
    panel_open = show_help = find_len_hl = clip_len = last_was_cut = out_nl = ndiags = 0;
    err_line = panel_sel = -1;
    set_text("", 0);
    const int8_t* arg = argc > 1 ? argv[1] : 0;
#else
int main(void) {
    reindex();
    int32_t argc = kos_sys_table()->get_argc ? kos_sys_table()->get_argc() : 0;
    const int8_t* arg = (argc > 1 && kos_sys_table()->get_arg) ? kos_sys_table()->get_arg(1) : 0;
#endif
    if (arg && (arg[0] == '-' && (arg[1] == 'h' || arg[1] == '-'))) {
        kos_puts((const int8_t*)"Usage: ide [FILE.c | PROJECT.kcc]\n  Edit, compile (F5) and run (F9) C programs. F1 inside shows the keys.\n");
        return 0;
    }
    if (arg) {
        if (is_project((const char*)arg)) open_project((const char*)arg);
        else load((const char*)arg);
    }
    else set_text("", 0);
    if (!arg) {
        static const char kTemplate[] =
            "#include <stdio.h>\n\nint main(void) {\n    printf(\"Hello from KOs!\\n\");\n    return 0;\n}\n";
        set_text(kTemplate, (int)sizeof(kTemplate) - 1);
        modified = 1;
        say("New program: F2 saves it, F9 runs it, F1 shows the keys", AT_MSG);
    }
    for (;;) {
        render();
        if (!handle_key(getkey())) break;
    }
    kos_clear();
    return 0;
}
