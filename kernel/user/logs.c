/* logs: reads, classifies and searches the system log (kernel/docs/logs.md).
 *
 *   logs                      its own window (desktop) or a kcurses panel (text console)
 *   logs --text [filters]     plain lines, as for captured output
 *   logs --summary [filters]  entries per type and level, as plain text
 * Filters: -l LEVEL (info, warn, error: that level or worse), -t TYPE,
 * -g TEXT (case ignored), -b N|last|all (the boot), --old (system.old). */
#include "gfx_demo_runtime.h"
#include "file_diagnostic.h"
#include "logs_screen.h"
#include <kos/logs_launch.h>

enum { DATA_MAX = 400u * 1024u, ENTRY_MAX = 12000u, CHUNK = KOS_SC_READ_AT_BYTES };

static char data[2][DATA_MAX];
static unsigned active_data;
static logs_entry entries[ENTRY_MAX];
static uint32_t selection[ENTRY_MAX];
static logs_book book;

static const char* path_of(int old) { return old ? "/var/log/system.old" : "/var/log/system.log"; }

/* Stage the snapshot in the inactive buffer. All book pointers keep referring
   to the previous buffer until the full bounded read has succeeded. */
static int32_t read_at(void* reader, uint32_t offset, char* dst,
                       uint32_t len, uint32_t* file_size) {
    const uint32_t h = *(const uint32_t*)reader;
    kos_user_read_at_t req = {offset, (uint32_t)dst, len, 0};
    const int32_t r = call(KOS_SC_FILE_READ_AT, h, (uint32_t)&req, sizeof req);
    if (r >= 0) *file_size = req.file_size;
    return r;
}

_Static_assert(LOGS_READ_INCOMPLETE == KOS_SC_E_IO, "read status ABI");
static int32_t load(int old) {
    const int32_t opened = call(KOS_SC_FILE_OPEN, (uint32_t)path_of(old), KOS_SC_OPEN_READ, 0);
    if (opened < 0) return opened;
    uint32_t h = (uint32_t)opened, skip = 0, len = 0;
    const unsigned staging = active_data ^ 1u;
    const int32_t r = logs_read_tail(read_at, &h, data[staging], DATA_MAX, CHUNK, &skip, &len);
    const int32_t closed = call(KOS_SC_FILE_CLOSE, h, 0, 0);
    if (r < 0) return r;
    if (closed < 0) return closed;
    book.entries = entries;
    book.capacity = ENTRY_MAX;
    logs_parse(&book, data[staging] + skip, len);
    active_data = staging;
    return 0;
}

/* ---- Plain text ------------------------------------------------------- */

static int pad(const char* s, uint32_t width, int right) {
    char spaces[24];
    const uint32_t n = length(s), fill = n < width ? width - n : 0;
    for (uint32_t i = 0; i < fill && i + 1 < sizeof spaces; ++i) spaces[i] = ' ';
    spaces[fill < sizeof spaces ? fill : sizeof spaces - 1] = 0;
    return right ? emit(spaces) && emit(s) : emit(s) && emit(spaces);
}

static const char* number(uint32_t v, char* out) {
    char d[11];
    unsigned k = 0, n = 0;
    do { d[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k) out[n++] = d[--k];
    out[n] = 0;
    return out;
}

static int emit_span(const char* s, uint32_t n) {
    char piece[129];
    while (n) {
        const uint32_t k = n < 128 ? n : 128;
        for (uint32_t i = 0; i < k; ++i) piece[i] = s[i];
        piece[k] = 0;
        if (!emit(piece)) return 0;
        s += k;
        n -= k;
    }
    return 1;
}

static int emit_boot_date(uint16_t boot) {
    if (!boot || boot > LOGS_MAX_BOOTS || !book.boot_date[boot - 1]) return 1;
    return emit_span(book.boot_date[boot - 1], book.boot_date_length[boot - 1]);
}

static int print_lines(const logs_filter* f) {
    const uint32_t n = logs_select(&book, f, selection, ENTRY_MAX);
    char t[16];
    for (uint32_t i = 0; i < n; ++i) {
        const logs_entry* e = &entries[selection[i]];
        int ok;
        if (e->boot_mark) {
            ok = emit("=== boot ") && emit(number(e->boot, t)) && emit(" ") && emit_boot_date(e->boot) && emit(" ===\n");
        } else {
            t[0] = 0;
            if (e->has_time) logs_format_time(e->ms, t);
            ok = emit("[") && pad(t, 10, 1) && emit("] ") && pad(logs_level_name(e->level), 6, 0) &&
                 pad(logs_type_name(e->type), 9, 0) && emit_span(e->text, e->text_length) && emit("\n");
        }
        if (!ok) return 1;
    }
    if (!n) emit(book.count ? "logs: no entry passes these filters\n" : "logs: the log is empty\n");
    return 0;
}

static int print_summary(const logs_filter* f, int old) {
    uint32_t counts[LOGS_TYPES][LOGS_LEVELS], total[LOGS_LEVELS] = {0, 0, 0};
    const uint32_t matched = logs_count_filtered(&book, f, counts);
    char t[16];
    emit(path_of(old)); emit(": "); emit(number(matched, t)); emit(" entries, ");
    emit(number(book.boots, t)); emit(book.boots == 1 ? " boot" : " boots");
    if (f->boot) { emit("; boot "); emit(number(f->boot, t)); emit(" "); emit_boot_date(f->boot); }
    emit("\nType        Errors   Warns    Info   Total\n");
    for (unsigned r = 0; r <= LOGS_TYPES; ++r) {
        const uint32_t* c = r < LOGS_TYPES ? counts[r] : total;
        if (r < LOGS_TYPES) for (unsigned l = 0; l < LOGS_LEVELS; ++l) total[l] += c[l];
        pad(r < LOGS_TYPES ? logs_type_name(r) : "All", 10, 0);
        pad(number(c[LOGS_ERROR], t), 8, 1);
        pad(number(c[LOGS_WARN], t), 8, 1);
        pad(number(c[LOGS_INFO], t), 8, 1);
        pad(number(c[0] + c[1] + c[2], t), 8, 1);
        emit("\n");
    }
    return 0;
}

/* ---- Arguments ---------------------------------------------------------- */

static const char usage[] =
    "Usage: logs [--text|--summary] [-l info|warn|error] [-t TYPE] [-g TEXT] [-b N|last|all] [--old]\n"
    "  Without --text or --summary: a window on the desktop, a panel in a text console.\n"
    "  Types: Kernel Services Files Network Desktop CPU Audio Users Journal Other\n";

static int bad(const char* what, const char* value) {
    emit("logs: "); emit(what); emit(value); emit("\n"); emit(usage);
    return 1;
}

static int run(int argc, const char* const* argv) {
    int plain = eq(argv[0], KOS_LOGS_PLAIN_ARGV0), summary = 0, old = 0;
    const char* boot = 0;
    logs_filter f;
    logs_filter_clear(&f);
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        const char* value = i + 1 < argc ? argv[i + 1] : 0;
        if (eq(a, "-h") || eq(a, "--help")) return emit(usage) ? 0 : 1;
        else if (eq(a, "--text")) plain = 1;
        else if (eq(a, "-s") || eq(a, "--summary")) summary = 1;
        else if (eq(a, "--old")) old = 1;
        else if ((eq(a, "-l") || eq(a, "-t") || eq(a, "-g") || eq(a, "-b")) && !value) return bad("missing value for ", a);
        else if (eq(a, "-l")) {
            const int l = logs_level_parse(value);
            if (l < 0) return bad("unknown level: ", value);
            f.min_level = (uint8_t)l; ++i;
        } else if (eq(a, "-t")) {
            const int t = logs_type_parse(value);
            if (t < 0) return bad("unknown type: ", value);
            f.type = (int8_t)t; ++i;
        } else if (eq(a, "-g")) {
            uint32_t n = 0;
            for (; value[n] && n < LOGS_SEARCH_MAX; ++n) f.search[n] = value[n];
            f.search[n] = 0; ++i;
        } else if (eq(a, "-b")) { boot = value; ++i; }
        else return bad("unknown option: ", a);
    }
    const int32_t status = load(old);
    if (status < 0) {
        file_problem("logs", path_of(old), status);
        if (status == KOS_SC_E_ACCESS) emit("logs: the system log is for root (su root)\n");
        if (status == KOS_SC_E_NOT_FOUND && !old) emit("logs: the journal has written nothing yet\n");
        return 1;
    }
    if (boot && !eq(boot, "all")) {
        uint32_t n = 0;
        if (eq(boot, "last")) n = book.boots;
        else for (const char* p = boot; *p; ++p) {
            if (*p < '0' || *p > '9' || n > 100000u) return bad("unknown boot: ", boot);
            n = n * 10u + (uint32_t)(*p - '0');
        }
        if (!n || n > book.boots) return bad("no such boot: ", boot);
        f.boot = (uint16_t)n;
    }
    if (summary) return print_summary(&f, old);
    if (!plain && logs_screen_open() != LOGS_SCREEN_PLAIN) {
        logs_screen_run(&book, selection, ENTRY_MAX, &f, old, load);
        logs_screen_close();
        return 0;
    }
    return print_lines(&f);
}

int main(void) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs,%0" : "=r"(cs));
    if ((cs & 3) != 3) return 2;
    const int argc = kos_argc();
    const char* argv[16];
    if (argc < 1 || argc > 16) return 1;
    for (int i = 0; i < argc; ++i) {
        argv[i] = kos_argv(i);
        if (!argv[i]) return 1;
    }
    return run(argc, argv);
}
