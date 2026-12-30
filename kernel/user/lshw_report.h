#pragma once
#include <kos/hw_inventory_format.h>

/* lshw's hardware inventory (#335): the views of System Info's Hardware tab
   as text or JSON, from the records KOS_SC_HW_INVENTORY returns. The wording
   comes from kos/hw_inventory_format.h, so both say the same thing.

   Identifiers are asked for only with --serials; the kernel grants them to
   root and withholds them from anyone else. Nothing here can show what a
   record withheld. Plain C without libc: the Ring 3 lshw and the host tests
   compile it; the caller gives the query and where the bytes go. */

typedef int32_t (*lshw_query_fn)(kos_hw_record_t* record, void* ctx);
typedef int (*lshw_write_fn)(void* ctx, const char* bytes, unsigned n);

/* Exit codes */
#define LSHW_EXIT_OK          0
#define LSHW_EXIT_UNAVAILABLE 1   /* the kernel gave no inventory */
#define LSHW_EXIT_USAGE       2
#define LSHW_EXIT_DENIED      3   /* --serials, but the caller is not root */

#define LSHW_ALL_VIEWS ((1u << KOS_HW_VIEWS) - 1u)

typedef struct lshw_out {
    lshw_write_fn write;
    void* ctx;
    unsigned n;
    int failed;
    char buf[512];
} lshw_out_t;

static inline void lshw_out_init(lshw_out_t* o, lshw_write_fn write, void* ctx) {
    o->write = write; o->ctx = ctx; o->n = 0; o->failed = 0;
}
static inline void lshw_flush(lshw_out_t* o) {
    if (o->n && !o->failed && !o->write(o->ctx, o->buf, o->n)) o->failed = 1;
    o->n = 0;
}
static inline void lshw_putc(lshw_out_t* o, char c) {
    if (o->n == sizeof o->buf) lshw_flush(o);
    o->buf[o->n++] = c;
}
static inline void lshw_puts(lshw_out_t* o, const char* s) {
    while (s && *s) lshw_putc(o, *s++);
}
static inline void lshw_putu(lshw_out_t* o, unsigned v) {
    char t[12];
    kos_hw_out_t w;
    kos_hw_out_init(&w, t, sizeof t);
    kos_hw_put_u(&w, v);
    lshw_puts(o, t);
}

/* A JSON string. Bytes outside printable ASCII are escaped as \u00XX, so
   the output is valid JSON whatever the firmware wrote. */
static inline void lshw_json_string(lshw_out_t* o, const char* s) {
    static const char hex[] = "0123456789abcdef";
    lshw_putc(o, '"');
    for (; s && *s; ++s) {
        const unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { lshw_putc(o, '\\'); lshw_putc(o, (char)c); }
        else if (c >= 0x20 && c < 0x7F) lshw_putc(o, (char)c);
        else {
            lshw_puts(o, "\\u00");
            lshw_putc(o, hex[c >> 4]);
            lshw_putc(o, hex[c & 15u]);
        }
    }
    lshw_putc(o, '"');
}
static inline const char* lshw_skip_spaces(const char* s) {
    while (s && *s == ' ') ++s;
    return s;
}

/* "hidden (reveal to show)" is the desktop's wording; the terminal's way
   to reveal is --serials */
static inline const char* lshw_value(const char* value) {
    const char* r = KOS_HW_HIDDEN_REVEAL;
    const char* v = value;
    while (v && *r && *v == *r) { ++v; ++r; }
    return v && !*r && !*v ? "hidden (lshw --serials shows it)" : value;
}

/* What can be done about a section's identifiers, or 0 when it has none */
static inline const char* lshw_access(int ids, unsigned result) {
    if (!ids || !(result & (KOS_HW_IDS_INCLUDED | KOS_HW_IDS_WITHHELD))) return 0;
    if (result & KOS_HW_IDS_INCLUDED) return "shown (asked for with --serials)";
    if ((result & KOS_HW_CALLER_ADMIN) && !(result & KOS_HW_IDS_DENIED)) return "hidden: lshw --serials shows them";
    return "hidden: only root can read them";
}

typedef struct lshw_report {
    lshw_query_fn query;
    void* ctx;
    unsigned views;     /* LSHW_ALL_VIEWS or a bit per KOS_HW_VIEW_* */
    int serials;        /* ask for identifiers */
    /* filled in */
    unsigned result;    /* every record's KOS_HW_IDS_* flags */
    int32_t error;      /* the summary's KOS_SC_* code when it failed */
} lshw_report_t;

static inline int32_t lshw_ask(lshw_report_t* rep, kos_hw_record_t* r, unsigned section, unsigned index, int ids) {
    kos_hw_request(r, section, index, ids);
    return rep->query(r, rep->ctx);
}

static inline int lshw_exit(const lshw_report_t* rep) {
    if (rep->error) return LSHW_EXIT_UNAVAILABLE;
    return rep->serials && (rep->result & KOS_HW_IDS_DENIED) ? LSHW_EXIT_DENIED : LSHW_EXIT_OK;
}

/* ---- text */

static inline int lshw_text_line(void* ctx, const char* label, const char* value) {
    lshw_out_t* o = (lshw_out_t*)ctx;
    lshw_puts(o, "  ");
    lshw_puts(o, label);
    if (value) { lshw_puts(o, ": "); lshw_puts(o, lshw_value(value)); }
    lshw_putc(o, '\n');
    return !o->failed;
}

/* The views as text; returns the exit code. */
static inline int lshw_text(lshw_report_t* rep, lshw_out_t* o) {
    kos_hw_record_t r;
    unsigned v, k, i;
    rep->result = 0;
    rep->error = lshw_ask(rep, &r, KOS_HW_SUMMARY, 0, 0);
    if (rep->error != KOS_SC_OK) {
        lshw_puts(o, "Hardware inventory: not available from the kernel (error ");
        lshw_putu(o, (unsigned)-rep->error);
        lshw_puts(o, ")\n");
        lshw_flush(o);
        return LSHW_EXIT_UNAVAILABLE;
    }
    const kos_hw_summary_t summary = r.u.summary;
    char scratch[96];
    kos_hw_out_t w;
    for (v = 0; v < KOS_HW_VIEWS; ++v) {
        if (!(rep->views & (1u << v))) continue;
        unsigned sec[3];
        unsigned char ids[3];
        const unsigned n = kos_hw_view_sections(v, sec, ids);
        lshw_puts(o, "\n== ");
        lshw_puts(o, kos_hw_view_name(v));
        lshw_puts(o, " ==\n");
        for (k = 0; k < n; ++k) {
            const unsigned id = sec[k], count = summary.count[id];
            if (n > 1 && (count || id == KOS_HW_DISK || id == KOS_HW_SYSTEM)) {
                lshw_puts(o, kos_hw_section_name(id));
                lshw_putc(o, '\n');
            }
            if (!count) {
                if (!kos_hw_quiet_when_empty(id)) lshw_text_line(o, "Status", kos_hw_absent(&summary, id));
                continue;
            }
            unsigned sources = 0, partial = 0, result = 0;
            for (i = 0; i < count; ++i) {
                if (lshw_ask(rep, &r, id, i, rep->serials && ids[k]) != KOS_SC_OK) {
                    lshw_text_line(o, "Status", "record not available");
                    continue;
                }
                sources |= r.sources;
                partial += r.status == KOS_HW_PARTIAL;
                result |= r.result;
                kos_hw_format(&r, lshw_text_line, o);
            }
            rep->result |= result;
            kos_hw_out_init(&w, scratch, sizeof scratch);
            kos_hw_put_sources(&w, sources);
            lshw_text_line(o, "Source", scratch);
            const char* st = kos_hw_section_status(summary.state[id], partial, id);
            if (st) lshw_text_line(o, "Status", st);
            const char* a = lshw_access(ids[k], result);
            if (a) lshw_text_line(o, "Identifiers", a);
        }
    }
    if (rep->serials && (rep->result & KOS_HW_IDS_DENIED))
        lshw_puts(o, "\nlshw: serial numbers and UUIDs withheld: only root can read them\n");
    lshw_flush(o);
    return lshw_exit(rep);
}

/* ---- overview: one line per view, for plain lshw */

typedef struct lshw_pick {
    const char* label[3];
    char value[3][72];
} lshw_pick_t;

/* Keeps the values of some labels of a record, as the views word them */
static inline int lshw_pick_line(void* ctx, const char* label, const char* value) {
    lshw_pick_t* p = (lshw_pick_t*)ctx;
    unsigned k;
    for (k = 0; k < 3; ++k) {
        const char* a = p->label[k];
        const char* b = label;
        if (!a || !value) continue;
        while (*a && *a == *b) { ++a; ++b; }
        if (*a || *b) continue;
        kos_hw_out_t w;
        kos_hw_out_init(&w, p->value[k], sizeof p->value[k]);
        kos_hw_put(&w, value);
    }
    return 1;
}
static inline int lshw_reported(const char* v) {
    const char* const absent[] = {"not reported", "not applicable", "placeholder", "hidden ("};
    unsigned k;
    if (!v[0]) return 0;
    for (k = 0; k < 4; ++k) {
        const char* a = absent[k];
        const char* b = v;
        while (*a && *a == *b) { ++a; ++b; }
        if (!*a) return 0;
    }
    return 1;
}
/* "Maker Product" from a system or board record, or "" */
static inline int lshw_pick(lshw_report_t* rep, kos_hw_record_t* r, unsigned section, const char* a,
                            const char* b, const char* c, lshw_pick_t* p) {
    unsigned k;
    p->label[0] = a; p->label[1] = b; p->label[2] = c;
    for (k = 0; k < 3; ++k) p->value[k][0] = 0;
    if (lshw_ask(rep, r, section, 0, 0) != KOS_SC_OK) return 0;
    kos_hw_format(r, lshw_pick_line, p);
    return 1;
}
static inline void lshw_put_named(lshw_out_t* o, const lshw_pick_t* p, unsigned n, const char* none) {
    unsigned k, any = 0;
    for (k = 0; k < n; ++k) {
        if (!lshw_reported(p->value[k])) continue;
        if (any++) lshw_putc(o, ' ');
        lshw_puts(o, p->value[k]);
    }
    if (!any) lshw_puts(o, none);
}
static inline void lshw_count(lshw_out_t* o, unsigned n, const char* one, const char* many) {
    lshw_putu(o, n);
    lshw_putc(o, ' ');
    lshw_puts(o, n == 1 ? one : many);
}

/* What plain lshw prints after the CPU part: a line per view, from the same
   records, never an identifier. Returns the exit code. */
static inline int lshw_overview(lshw_report_t* rep, lshw_out_t* o) {
    kos_hw_record_t r;
    lshw_pick_t p;
    unsigned i;
    rep->result = 0;
    rep->error = lshw_ask(rep, &r, KOS_HW_SUMMARY, 0, 0);
    lshw_puts(o, "Hardware inventory (lshw -s all for every detail, lshw -h for options):\n");
    if (rep->error != KOS_SC_OK) {
        lshw_puts(o, "  not available from the kernel (error ");
        lshw_putu(o, (unsigned)-rep->error);
        lshw_puts(o, ")\n");
        lshw_flush(o);
        return LSHW_EXIT_UNAVAILABLE;
    }
    const kos_hw_summary_t m = r.u.summary;
    const uint32_t* count = m.count;

    lshw_puts(o, "  Computer: ");
    if (!count[KOS_HW_SYSTEM]) lshw_puts(o, kos_hw_absent(&m, KOS_HW_SYSTEM));
    else {
        lshw_pick(rep, &r, KOS_HW_SYSTEM, "Manufacturer", "Product", "Version", &p);
        lshw_put_named(o, &p, 2, "not described by the firmware");
    }
    lshw_puts(o, "\n  Board: ");
    if (!count[KOS_HW_BOARD]) lshw_puts(o, kos_hw_absent(&m, KOS_HW_BOARD));
    else {
        lshw_pick(rep, &r, KOS_HW_BOARD, "Manufacturer", "Product", "Version", &p);
        lshw_put_named(o, &p, 2, "not described by the firmware");
    }
    lshw_puts(o, "\n  BIOS/UEFI: ");
    if (!count[KOS_HW_FIRMWARE]) lshw_puts(o, kos_hw_absent(&m, KOS_HW_FIRMWARE));
    else {
        const int ok = lshw_pick(rep, &r, KOS_HW_FIRMWARE, "Vendor", "Version", 0, &p);
        lshw_put_named(o, &p, 2, ok ? "firmware not described" : "record not available");
        const unsigned boot = r.u.firmware.boot;
        if (ok)
            lshw_puts(o, boot == KOS_HW_BOOT_BIOS ? "; BIOS boot" : boot == KOS_HW_BOOT_UEFI ? "; UEFI boot"
                                                                                       : "; boot mode not verified");
    }
    lshw_puts(o, "\n  Memory: ");
    if (!count[KOS_HW_MEMORY]) lshw_puts(o, kos_hw_absent(&m, KOS_HW_MEMORY));
    else {
        unsigned lo = 0, hi = 0, installed = 0, empty = 0;
        for (i = 0; i < count[KOS_HW_MEMORY]; ++i) {
            if (lshw_ask(rep, &r, KOS_HW_MEMORY, i, 0) != KOS_SC_OK) continue;
            if (r.u.memory.slot == KOS_HW_SLOT_EMPTY) { ++empty; continue; }
            if (r.u.memory.slot != KOS_HW_SLOT_INSTALLED) continue;
            ++installed;
            const unsigned before = lo;
            lo += r.u.memory.size_kib_lo;
            hi += r.u.memory.size_kib_hi + (lo < before);
        }
        lshw_count(o, count[KOS_HW_MEMORY], "slot", "slots");
        lshw_puts(o, ", ");
        lshw_count(o, installed, "module", "modules");
        if (installed && (lo || hi)) {
            char size[24];
            kos_hw_out_t w;
            kos_hw_out_init(&w, size, sizeof size);
            kos_hw_put_kib(&w, lo, hi);
            lshw_puts(o, " (");
            lshw_puts(o, size);
            lshw_putc(o, ')');
        }
        if (empty) { lshw_puts(o, ", "); lshw_putu(o, empty); lshw_puts(o, " empty"); }
    }
    lshw_puts(o, "\n  Disks: ");
    if (!count[KOS_HW_DISK]) lshw_puts(o, kos_hw_absent(&m, KOS_HW_DISK));
    else {
        lshw_count(o, count[KOS_HW_DISK], "drive", "drives");
        lshw_puts(o, ", ");
        lshw_count(o, count[KOS_HW_VOLUME], "volume", "volumes");
    }
    if (count[KOS_HW_STORAGE_GAP]) {
        lshw_puts(o, ", ");
        lshw_count(o, count[KOS_HW_STORAGE_GAP], "controller not read", "controllers not read");
    }
    lshw_puts(o, "\n  PCI: ");
    if (!count[KOS_HW_PCI]) lshw_puts(o, kos_hw_absent(&m, KOS_HW_PCI));
    else {
        unsigned bound = 0;
        for (i = 0; i < count[KOS_HW_PCI]; ++i)
            if (lshw_ask(rep, &r, KOS_HW_PCI, i, 0) == KOS_SC_OK && r.u.pci.driver[0]) ++bound;
        lshw_count(o, count[KOS_HW_PCI], "function", "functions");
        lshw_puts(o, ", ");
        lshw_putu(o, bound);
        lshw_puts(o, " with a driver");
    }
    lshw_puts(o, "\nSerial numbers and UUIDs: hidden (root: lshw -s all --serials)\n");
    lshw_flush(o);
    return LSHW_EXIT_OK;
}

/* ---- JSON */

typedef struct lshw_json_fields {
    lshw_out_t* o;
    int first;
} lshw_json_fields_t;

static inline int lshw_json_field(void* ctx, const char* label, const char* value) {
    lshw_json_fields_t* f = (lshw_json_fields_t*)ctx;
    lshw_puts(f->o, f->first ? "{\"label\":" : ",{\"label\":");
    f->first = 0;
    lshw_json_string(f->o, lshw_skip_spaces(label));
    lshw_puts(f->o, ",\"value\":");
    if (value) lshw_json_string(f->o, lshw_value(value));
    else lshw_puts(f->o, "null");
    lshw_putc(f->o, '}');
    return !f->o->failed;
}

static inline void lshw_json_key(lshw_out_t* o, const char* key) {
    lshw_json_string(o, key);
    lshw_putc(o, ':');
}
static inline void lshw_json_text(lshw_out_t* o, const char* key, const char* value) {
    lshw_putc(o, ',');
    lshw_json_key(o, key);
    if (value) lshw_json_string(o, value);
    else lshw_puts(o, "null");
}

/* The views as one JSON object (format "kos-lshw", version 1); returns the
   exit code. Values are the text of the Hardware tab: one wording. */
static inline int lshw_json(lshw_report_t* rep, lshw_out_t* o) {
    kos_hw_record_t r;
    unsigned v, k, i, bit;
    rep->result = 0;
    lshw_puts(o, "{\"format\":\"kos-lshw\",\"version\":1");
    rep->error = lshw_ask(rep, &r, KOS_HW_SUMMARY, 0, 0);
    if (rep->error != KOS_SC_OK) {
        lshw_puts(o, ",\"error\":\"the hardware inventory is not available from the kernel\",\"code\":");
        lshw_puts(o, "-");
        lshw_putu(o, (unsigned)-rep->error);
        lshw_puts(o, "}\n");
        lshw_flush(o);
        return LSHW_EXIT_UNAVAILABLE;
    }
    const kos_hw_summary_t summary = r.u.summary;
    lshw_puts(o, ",\"inventory_version\":");
    lshw_putu(o, KOS_HW_INVENTORY_VERSION);
    lshw_json_text(o, "caller", (r.result & KOS_HW_CALLER_ADMIN) ? "administrator" : "user");
    lshw_puts(o, ",\"serials_requested\":");
    lshw_puts(o, rep->serials ? "true" : "false");
    lshw_puts(o, ",\"views\":[");
    int first_view = 1;
    for (v = 0; v < KOS_HW_VIEWS; ++v) {
        if (!(rep->views & (1u << v))) continue;
        unsigned sec[3];
        unsigned char ids[3];
        const unsigned n = kos_hw_view_sections(v, sec, ids);
        if (!first_view) lshw_putc(o, ',');
        first_view = 0;
        lshw_putc(o, '{');
        lshw_json_key(o, "key");
        lshw_json_string(o, kos_hw_view_key(v));
        lshw_json_text(o, "name", kos_hw_view_name(v));
        lshw_puts(o, ",\"sections\":[");
        for (k = 0; k < n; ++k) {
            const unsigned id = sec[k], count = summary.count[id], state = summary.state[id];
            if (k) lshw_putc(o, ',');
            lshw_putc(o, '{');
            lshw_json_key(o, "key");
            lshw_json_string(o, kos_hw_section_key(id));
            lshw_json_text(o, "name", kos_hw_section_name(id));
            lshw_json_text(o, "state", state == KOS_HW_SECTION_TRUNCATED ? "truncated"
                                       : state == KOS_HW_SECTION_UNAVAILABLE ? "unavailable" : "ok");
            lshw_json_text(o, "reason", count ? 0 : kos_hw_absent(&summary, id));
            lshw_puts(o, ",\"records\":[");
            unsigned sources = 0, partial = 0, result = 0, shown = 0;
            for (i = 0; i < count; ++i) {
                const int32_t code = lshw_ask(rep, &r, id, i, rep->serials && ids[k]);
                if (shown++) lshw_putc(o, ',');
                lshw_puts(o, "{\"index\":");
                lshw_putu(o, i);
                if (code != KOS_SC_OK) {
                    lshw_json_text(o, "status", "not available");
                    lshw_putc(o, '}');
                    continue;
                }
                sources |= r.sources;
                partial += r.status == KOS_HW_PARTIAL;
                result |= r.result;
                lshw_json_text(o, "status", r.status == KOS_HW_PARTIAL ? "partial" : "complete");
                lshw_puts(o, ",\"fields\":[");
                lshw_json_fields_t f;
                f.o = o; f.first = 1;
                kos_hw_format(&r, lshw_json_field, &f);
                lshw_puts(o, "]}");
            }
            rep->result |= result;
            lshw_puts(o, "],\"sources\":[");
            int first_source = 1;
            for (bit = 1; bit <= KOS_HW_FROM_MOUNT; bit <<= 1) {
                if (!(sources & bit)) continue;
                if (!first_source) lshw_putc(o, ',');
                first_source = 0;
                lshw_json_string(o, kos_hw_source_name(bit));
            }
            lshw_putc(o, ']');
            lshw_json_text(o, "status", kos_hw_section_status(state, partial, id));
            lshw_json_text(o, "identifiers", lshw_access(ids[k], result));
            lshw_putc(o, '}');
        }
        lshw_puts(o, "]}");
    }
    lshw_putc(o, ']');
    lshw_json_text(o, "warning", rep->serials && (rep->result & KOS_HW_IDS_DENIED)
                                     ? "serial numbers and UUIDs withheld: only root can read them" : 0);
    lshw_puts(o, "}\n");
    lshw_flush(o);
    return lshw_exit(rep);
}

/* Parses lshw -s's list ("computer,disks"; "all"; "cpu" for the classic
   CPU, memory and boot PCI lines). Returns 0 and the bad word on error. */
static inline int lshw_parse_sections(const char* list, unsigned* views, int* cpu, const char** bad) {
    *views = 0;
    *cpu = 0;
    while (*list) {
        const char* word = list;
        unsigned len = 0, v, matched = 0;
        while (list[len] && list[len] != ',') ++len;
        list += len + (list[len] == ',');
        if (!len) continue;
        for (v = 0; v <= KOS_HW_VIEWS + 1u && !matched; ++v) {
            const char* key = v < KOS_HW_VIEWS ? kos_hw_view_key(v) : v == KOS_HW_VIEWS ? "cpu" : "all";
            unsigned j = 0;
            while (j < len && key[j] && key[j] == word[j]) ++j;
            if (j != len || key[j]) continue;
            matched = 1;
            if (v < KOS_HW_VIEWS) *views |= 1u << v;
            else if (v == KOS_HW_VIEWS) *cpu = 1;
            else { *views = LSHW_ALL_VIEWS; *cpu = 1; }
        }
        if (!matched) { *bad = word; return 0; }
    }
    return *views || *cpu;
}
