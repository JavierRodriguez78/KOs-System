/* The system log as entries: see logs_view.h */
#include "logs_view.h"

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }
static int letter(char c) { c = lower(c); return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

/* `word` (lower case, terminated) in text[0..n), case ignored; with
   word_start it must not follow a letter or digit ("fault" is not in "default") */
static int find(const char* text, uint32_t n, const char* word, int word_start) {
    uint32_t w = 0;
    while (word[w]) ++w;
    if (!w || w > n) return 0;
    for (uint32_t i = 0; i + w <= n; ++i) {
        if (word_start && i && letter(text[i - 1])) continue;
        uint32_t k = 0;
        while (k < w && lower(text[i + k]) == word[k]) ++k;
        if (k == w) return 1;
    }
    return 0;
}

int logs_contains(const char* text, uint32_t n, const char* needle) {
    char low[LOGS_SEARCH_MAX + 1];
    uint32_t k = 0;
    for (; needle[k] && k < LOGS_SEARCH_MAX; ++k) low[k] = lower(needle[k]);
    low[k] = 0;
    return k == 0 || find(text, n, low, 0);
}

/* ---- Levels ------------------------------------------------------------ */

static const char* const kErrorWords[] = {
    "fail", "error", "panic", "fault", "cannot", "can't", "unable", "denied", "corrupt",
    "abort", "exception", "fatal",
};
static const char* const kWarnWords[] = {
    "warn", "timeout", "timed out", "not found", "missing", "disabled", "skip", "fallback",
    "unavailable", "no ", "not ", "lost", "retry", "refused", "invalid", "stale", "unknown",
    "dropped", "ignored", "deprecated", "limit reached",
};

uint8_t logs_classify_level(const char* text, uint32_t n) {
    for (unsigned i = 0; i < sizeof kErrorWords / sizeof kErrorWords[0]; ++i)
        if (find(text, n, kErrorWords[i], 1)) return LOGS_ERROR;
    for (unsigned i = 0; i < sizeof kWarnWords / sizeof kWarnWords[0]; ++i)
        if (find(text, n, kWarnWords[i], 1)) return LOGS_WARN;
    return LOGS_INFO;
}

/* ---- Types: the first word of this table found in the message --------- */

typedef struct { const char* word; uint8_t type; } type_word;
static const type_word kTypeWords[] = {
    {"journal", LOGS_TYPE_JOURNAL},
    /* Boot stages and the kernel's own start-up */
    {"boot stage", LOGS_TYPE_KERNEL}, {"multitasking", LOGS_TYPE_KERNEL},
    {"thread manager", LOGS_TYPE_KERNEL}, {"system threads", LOGS_TYPE_KERNEL},
    {"preemptive", LOGS_TYPE_KERNEL},
    {"servicemanager", LOGS_TYPE_SERVICES}, {"service start", LOGS_TYPE_SERVICES},
    /* Domains */
    {"network", LOGS_TYPE_NETWORK}, {"netstack", LOGS_TYPE_NETWORK}, {"net.", LOGS_TYPE_NETWORK},
    {"dhcp", LOGS_TYPE_NETWORK}, {"dns", LOGS_TYPE_NETWORK}, {"tcp", LOGS_TYPE_NETWORK},
    {"udp", LOGS_TYPE_NETWORK}, {"icmp", LOGS_TYPE_NETWORK}, {"e1000", LOGS_TYPE_NETWORK},
    {"rtl81", LOGS_TYPE_NETWORK}, {"ipv4", LOGS_TYPE_NETWORK}, {"public ip", LOGS_TYPE_NETWORK},
    {"provider:", LOGS_TYPE_NETWORK}, {"ipinfo", LOGS_TYPE_NETWORK}, {"ip:", LOGS_TYPE_NETWORK},
    {"mask:", LOGS_TYPE_NETWORK}, {"gateway", LOGS_TYPE_NETWORK}, {"arp", LOGS_TYPE_NETWORK},
    {"ethernet", LOGS_TYPE_NETWORK}, {"eth0", LOGS_TYPE_NETWORK},
    {"filesystem", LOGS_TYPE_FILES}, {"vfat", LOGS_TYPE_FILES}, {"fat32", LOGS_TYPE_FILES},
    {"fat16", LOGS_TYPE_FILES}, {"disk", LOGS_TYPE_FILES}, {"ata", LOGS_TYPE_FILES},
    {"storage", LOGS_TYPE_FILES}, {"mount", LOGS_TYPE_FILES},
    {"audio", LOGS_TYPE_AUDIO}, {"hda", LOGS_TYPE_AUDIO}, {"sound", LOGS_TYPE_AUDIO},
    {"pcm", LOGS_TYPE_AUDIO}, {"ogg", LOGS_TYPE_AUDIO},
    {"user", LOGS_TYPE_USERS}, {"login", LOGS_TYPE_USERS}, {"session", LOGS_TYPE_USERS},
    {"account", LOGS_TYPE_USERS}, {"passwd", LOGS_TYPE_USERS}, {"logout", LOGS_TYPE_USERS},
    {"winman", LOGS_TYPE_DESKTOP}, {"window", LOGS_TYPE_DESKTOP}, {"compositor", LOGS_TYPE_DESKTOP},
    {"[wm]", LOGS_TYPE_DESKTOP}, {"gpu", LOGS_TYPE_DESKTOP}, {"graphics", LOGS_TYPE_DESKTOP},
    {"gfx", LOGS_TYPE_DESKTOP}, {"framebuffer", LOGS_TYPE_DESKTOP}, {"banner", LOGS_TYPE_DESKTOP},
    {"vga", LOGS_TYPE_DESKTOP}, {"svga", LOGS_TYPE_DESKTOP}, {"mouse", LOGS_TYPE_DESKTOP},
    {"keyboard", LOGS_TYPE_DESKTOP}, {"cursor", LOGS_TYPE_DESKTOP}, {"desktop", LOGS_TYPE_DESKTOP},
    {"display", LOGS_TYPE_DESKTOP}, {"shell", LOGS_TYPE_DESKTOP}, {"kbd", LOGS_TYPE_DESKTOP},
    {"cpu", LOGS_TYPE_CPU}, {"smp", LOGS_TYPE_CPU}, {"scheduler", LOGS_TYPE_CPU},
    {"thread", LOGS_TYPE_CPU}, {"apic", LOGS_TYPE_CPU}, {"quota", LOGS_TYPE_CPU},
    {"telemetry", LOGS_TYPE_CPU}, {"tsc", LOGS_TYPE_CPU}, {"fpu", LOGS_TYPE_CPU},
    {"process", LOGS_TYPE_CPU},
    /* What is left */
    {"service", LOGS_TYPE_SERVICES}, {"initd", LOGS_TYPE_SERVICES}, {"init.d", LOGS_TYPE_SERVICES},
    {"daemon", LOGS_TYPE_SERVICES},
    {"kernel", LOGS_TYPE_KERNEL}, {"boot", LOGS_TYPE_KERNEL}, {"acpi", LOGS_TYPE_KERNEL},
    {"pci", LOGS_TYPE_KERNEL}, {"memory", LOGS_TYPE_KERNEL}, {"heap", LOGS_TYPE_KERNEL},
    {"paging", LOGS_TYPE_KERNEL}, {"time zone", LOGS_TYPE_KERNEL}, {"rtc", LOGS_TYPE_KERNEL},
    {"interrupt", LOGS_TYPE_KERNEL}, {"irq", LOGS_TYPE_KERNEL},
    {"/var", LOGS_TYPE_FILES}, {"file", LOGS_TYPE_FILES},
};

uint8_t logs_classify_type(const char* text, uint32_t n) {
    for (unsigned i = 0; i < sizeof kTypeWords / sizeof kTypeWords[0]; ++i)
        if (find(text, n, kTypeWords[i].word, 1)) return kTypeWords[i].type;
    return LOGS_TYPE_OTHER;
}

/* ---- Names ------------------------------------------------------------- */

static const char* const kLevelNames[LOGS_LEVELS] = {"INFO", "WARN", "ERROR"};
static const char* const kTypeNames[LOGS_TYPES] = {
    "Kernel", "Services", "Files", "Network", "Desktop", "CPU", "Audio", "Users", "Journal", "Other",
};

const char* logs_level_name(unsigned level) { return level < LOGS_LEVELS ? kLevelNames[level] : "?"; }
const char* logs_type_name(unsigned type) { return type < LOGS_TYPES ? kTypeNames[type] : "?"; }

/* 1 when `name` is a start of `full` (at least one character), case ignored */
static int starts(const char* full, const char* name) {
    if (!name || !*name) return 0;
    while (*name) if (lower(*name++) != lower(*full++)) return 0;
    return 1;
}

int logs_level_parse(const char* name) {
    for (unsigned i = 0; i < LOGS_LEVELS; ++i) if (starts(kLevelNames[i], name)) return (int)i;
    if (starts("warning", name)) return LOGS_WARN;
    if (starts("all", name)) return LOGS_INFO;
    return -1;
}

int logs_type_parse(const char* name) {
    for (unsigned i = 0; i < LOGS_TYPES; ++i) if (starts(kTypeNames[i], name)) return (int)i;
    if (starts("fs", name)) return LOGS_TYPE_FILES;
    if (starts("net", name)) return LOGS_TYPE_NETWORK;
    return -1;
}

uint32_t logs_format_time(uint32_t ms, char* out) {
    char digits[10];
    uint32_t k = 0, n = 0, s = ms / 1000u;
    do { digits[k++] = (char)('0' + s % 10u); s /= 10u; } while (s);
    while (k) out[n++] = digits[--k];
    out[n++] = '.';
    out[n++] = (char)('0' + ms % 1000u / 100u);
    out[n++] = (char)('0' + ms % 100u / 10u);
    out[n++] = (char)('0' + ms % 10u);
    out[n] = 0;
    return n;
}

/* ---- Parsing ----------------------------------------------------------- */

static int prefix(const char* s, uint32_t n, const char* p) {
    uint32_t i = 0;
    for (; p[i]; ++i) if (i >= n || s[i] != p[i]) return 0;
    return 1;
}

/* "[     0.290] " -> the milliseconds; 0 when the line has no such time */
static int parse_time(const char* s, uint32_t n, uint32_t* ms, uint32_t* used) {
    uint32_t i = 0, secs = 0, frac = 0, digits = 0, fdigits = 0;
    if (n < 4 || s[0] != '[') return 0;
    for (i = 1; i < n && s[i] == ' '; ++i) {}
    for (; i < n && s[i] >= '0' && s[i] <= '9' && digits < 9; ++i, ++digits) secs = secs * 10u + (uint32_t)(s[i] - '0');
    if (!digits || i >= n || s[i] != '.') return 0;
    for (++i; i < n && s[i] >= '0' && s[i] <= '9' && fdigits < 3; ++i, ++fdigits) frac = frac * 10u + (uint32_t)(s[i] - '0');
    if (fdigits != 3 || i >= n || s[i] != ']') return 0;
    ++i;
    if (i < n && s[i] == ' ') ++i;
    *ms = secs * 1000u + frac;
    *used = i;
    return 1;
}

static void add(logs_book* book, const logs_entry* e) {
    if (!book->capacity) { ++book->dropped; return; }
    if (book->count == book->capacity) {
        /* Keep the newest: drop the oldest quarter at once */
        uint32_t drop = book->capacity / 4u;
        if (!drop) drop = 1;
        for (uint32_t i = drop; i < book->count; ++i) book->entries[i - drop] = book->entries[i];
        book->count -= drop;
        book->dropped += drop;
    }
    book->entries[book->count++] = *e;
}

static void add_line(logs_book* book, const char* s, uint32_t n) {
    while (n && (s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) --n;
    if (!n) return;
    logs_entry e;
    e.has_time = 0;
    e.boot_mark = 0;
    e.ms = 0;
    uint32_t used = 0;
    if (parse_time(s, n, &e.ms, &used)) { e.has_time = 1; s += used; n -= used; }
    while (n && (*s == ' ' || *s == '\t')) { ++s; --n; }   /* "  IP: ..." continuations */
    if (!n) return;
    if (n > 0xFFFFu) n = 0xFFFFu;
    e.text = s;
    e.text_length = (uint16_t)n;
    if (!e.has_time && prefix(s, n, "--- KOs boot ")) {
        if (book->boots < 0xFFFFu) ++book->boots;
        e.boot_mark = 1;
        e.level = LOGS_INFO;
        e.type = LOGS_TYPE_KERNEL;
        if (book->boots <= LOGS_MAX_BOOTS) {
            /* The date: after the prefix, up to " (" or " ---" */
            const char* d = s + 13;
            uint32_t k = 0;
            while (13 + k < n && d[k] != '(' && !(d[k] == ' ' && 13 + k + 1 < n && (d[k + 1] == '(' || d[k + 1] == '-'))) ++k;
            book->boot_date[book->boots - 1] = d;
            book->boot_date_length[book->boots - 1] = (uint8_t)(k > 40 ? 40 : k);
        }
    } else if (!e.has_time && prefix(s, n, "--- ")) {
        e.type = LOGS_TYPE_JOURNAL;   /* the journal's own notes (lines lost, rotation) */
        e.level = find(s, n, "lost", 1) ? LOGS_WARN : LOGS_INFO;
    } else {
        e.level = logs_classify_level(s, n);
        e.type = logs_classify_type(s, n);
    }
    e.boot = book->boots;
    add(book, &e);
}

uint32_t logs_parse(logs_book* book, const char* data, uint32_t length) {
    book->count = 0;
    book->dropped = 0;
    book->boots = 0;
    for (unsigned i = 0; i < LOGS_MAX_BOOTS; ++i) { book->boot_date[i] = 0; book->boot_date_length[i] = 0; }
    uint32_t start = 0;
    for (uint32_t i = 0; i <= length; ++i) {
        if (i == length || data[i] == '\n' || data[i] == 0) {
            if (i > start) add_line(book, data + start, i - start);
            start = i + 1;
        }
    }
    return book->count;
}

/* ---- Filtering --------------------------------------------------------- */

void logs_filter_clear(logs_filter* f) {
    f->min_level = LOGS_INFO;
    f->type = -1;
    f->boot = 0;
    f->search[0] = 0;
}

int logs_match(const logs_entry* e, const logs_filter* f) {
    if (e->level < f->min_level) return 0;
    if (f->type >= 0 && e->type != (uint8_t)f->type) return 0;
    if (f->boot && e->boot != f->boot) return 0;
    return logs_contains(e->text, e->text_length, f->search);
}

uint32_t logs_select(const logs_book* book, const logs_filter* f, uint32_t* out, uint32_t capacity) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < book->count && n < capacity; ++i)
        if (logs_match(&book->entries[i], f)) out[n++] = i;
    return n;
}

uint32_t logs_count_filtered(const logs_book* book, const logs_filter* filter,
                             uint32_t counts[LOGS_TYPES][LOGS_LEVELS]) {
    uint32_t total = 0;
    for (unsigned t = 0; t < LOGS_TYPES; ++t)
        for (unsigned l = 0; l < LOGS_LEVELS; ++l) counts[t][l] = 0;
    for (uint32_t i = 0; i < book->count; ++i) {
        const logs_entry* e = &book->entries[i];
        if (!logs_match(e, filter)) continue;
        if (e->type < LOGS_TYPES && e->level < LOGS_LEVELS) {
            ++counts[e->type][e->level];
            ++total;
        }
    }
    return total;
}

void logs_count(const logs_book* book, uint16_t boot, uint32_t counts[LOGS_TYPES][LOGS_LEVELS]) {
    logs_filter filter;
    logs_filter_clear(&filter);
    filter.boot = boot;
    (void)logs_count_filtered(book, &filter, counts);
}

int32_t logs_read_tail(logs_read_fn read, void* reader, char* scratch,
                       uint32_t capacity, uint32_t chunk, uint32_t* skip, uint32_t* length) {
    if (!capacity || !chunk) return LOGS_READ_INCOMPLETE;
    uint32_t size = 0;
    int32_t r = read(reader, 0, scratch, 0, &size);
    if (r < 0) return r;
    if (r != 0) return LOGS_READ_INCOMPLETE;
    const uint32_t start = size > capacity ? size - capacity : 0;
    const uint32_t needed = size - start;
    uint32_t done = 0;
    while (done < needed) {
        const uint32_t remaining = needed - done;
        const uint32_t n = remaining < chunk ? remaining : chunk;
        uint32_t observed = 0;
        r = read(reader, start + done, scratch + done, n, &observed);
        if (r < 0) return r;
        // An append after the initial size is fine; a shorter snapshot is not.
        if ((uint32_t)r != n || observed < size) return LOGS_READ_INCOMPLETE;
        done += n;
    }
    uint32_t first = 0;
    if (start) while (first < done && scratch[first++] != '\n') {}
    *skip = first;
    *length = done - first;
    return 0;
}
