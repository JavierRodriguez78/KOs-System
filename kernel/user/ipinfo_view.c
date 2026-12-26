/* ipinfo's report as screen lines: see ipinfo_view.h */
#include "ipinfo_view.h"

static int starts(const char* s, uint32_t n, const char* prefix) {
    uint32_t i = 0;
    for (; prefix[i]; ++i)
        if (i >= n || s[i] != prefix[i]) return 0;
    return 1;
}

static int contains(const char* s, uint32_t n, const char* word) {
    for (uint32_t i = 0; i < n; ++i)
        if (starts(s + i, n - i, word)) return 1;
    return 0;
}

/* The first ": " in s[0..n), or n */
static uint32_t colon_space(const char* s, uint32_t n) {
    for (uint32_t i = 0; i + 1 < n; ++i)
        if (s[i] == ':' && s[i + 1] == ' ') return i;
    return n;
}

static void trim(const char** s, uint32_t* n) {
    while (*n && **s == ' ') { ++*s; --*n; }
    while (*n && (*s)[*n - 1] == ' ') --*n;
}

typedef struct {
    ipinfo_line* out;
    unsigned max, count, columns;
    ipinfo_layout_info* info;
} layout;

static void push(layout* l, ipinfo_line line) {
    if (l->count < l->max) l->out[l->count++] = line;
    else l->info->truncated = 1;
}

/* Pieces of at most `width` characters, broken after a space when one is
   near enough */
static uint32_t piece(const char* s, uint32_t n, unsigned width) {
    if (n <= width) return n;
    uint32_t cut = width;
    while (cut > width / 2 && s[cut] != ' ') --cut;
    return cut > width / 2 ? cut : width;
}

/* A line of text, or a field, wrapped. The field's label goes on its first
   line only; the rest continue in the value column. */
static void wrapped(layout* l, uint8_t kind, uint8_t tone, uint8_t level,
                    const char* label, uint32_t label_n, const char* s, uint32_t n) {
    const unsigned indent = kind == IPINFO_LINE_TEXT || kind == IPINFO_LINE_LIST ? 2u * level
                                                                                : IPINFO_LABEL_COLUMNS + 1u;
    const unsigned width = l->columns > indent + 8u ? l->columns - indent : 8u;
    uint8_t first = 1;
    do {
        const uint32_t take = piece(s, n, width);
        ipinfo_line line = {kind, tone, level, first, (uint16_t)label_n, (uint16_t)take, label, s};
        push(l, line);
        s += take; n -= take;
        while (n && *s == ' ') { ++s; --n; }
        if (kind == IPINFO_LINE_FIELD) { kind = IPINFO_LINE_MORE; label = 0; label_n = 0; }
        first = 0;
    } while (n);
}

static void head(layout* l, const char* title, uint32_t title_n, const char* source, uint32_t source_n) {
    if (l->info->sections) push(l, (ipinfo_line){IPINFO_LINE_BLANK, 0, 0, 1, 0, 0, 0, 0});
    const unsigned room = l->columns > 4 ? l->columns - 2 : l->columns;
    if (title_n > room) title_n = room;
    /* A source too long to share the line ("93.184.215.14:443, TLSv1.3, ...") goes under it */
    const int below = title_n + source_n + 3 > room;
    push(l, (ipinfo_line){IPINFO_LINE_HEAD, IPINFO_TONE_NORMAL, 0, 1, (uint16_t)(below ? 0 : source_n),
                          (uint16_t)title_n, source, title});
    ++l->info->sections;
    if (below && source_n) wrapped(l, IPINFO_LINE_TEXT, IPINFO_TONE_MUTED, 0, 0, 0, source, source_n);
}

static uint8_t field_tone(const char* label, uint32_t label_n, const char* v, uint32_t n) {
    if (label_n == 7 && starts(label, label_n, "Verdict")) {
        if (starts(v, n, "valid")) return IPINFO_TONE_GOOD;
        if (starts(v, n, "NOT VALID")) return IPINFO_TONE_BAD;
        return IPINFO_TONE_WARN;
    }
    if (label_n == 5 && starts(label, label_n, "Valid") && contains(v, n, "(expired")) return IPINFO_TONE_BAD;
    if (contains(v, n, "none (")) return IPINFO_TONE_MUTED;
    return IPINFO_TONE_NORMAL;
}

static uint8_t more_tone(const char* s, uint32_t n) {
    if (contains(s, n, " is NOT among them")) return IPINFO_TONE_BAD;
    if (contains(s, n, " is among them")) return IPINFO_TONE_GOOD;
    /* a sentence explains; a single word (a name server's name) is data */
    return contains(s, n, " ") ? IPINFO_TONE_MUTED : IPINFO_TONE_NORMAL;
}

/* A section heading: "Title (source)", "Title: note" or both */
static void heading(layout* l, const char* s, uint32_t n) {
    const char *note = 0, *source = 0;
    uint32_t note_n = 0, source_n = 0;
    uint8_t tone = IPINFO_TONE_WARN;
    if (starts(s, n, "ipinfo: ")) {             /* the name does not exist, no network */
        note = s + 8; note_n = n - 8; n = 6; tone = IPINFO_TONE_BAD;
    } else {
        const uint32_t c = colon_space(s, n);
        if (c < n) { note = s + c + 2; note_n = n - c - 2; n = c; }
    }
    trim(&s, &n);
    if (n && s[n - 1] == ')') {
        for (uint32_t i = 0; i + 1 < n; ++i)
            if (s[i] == ' ' && s[i + 1] == '(') {
                source = s + i + 2; source_n = n - i - 3; n = i;
                break;
            }
    }
    head(l, s, n, source, source_n);
    if (note) {
        trim(&note, &note_n);
        if (note_n) wrapped(l, IPINFO_LINE_TEXT, tone, 0, 0, 0, note, note_n);
    }
}

unsigned ipinfo_layout(const char* report, uint32_t length, unsigned columns,
                       ipinfo_line* out, unsigned max, ipinfo_layout_info* info) {
    static const ipinfo_layout_info none;
    *info = none;
    layout l = {out, max, 0, columns < 24 ? 24 : columns, info};
    uint8_t previous = IPINFO_LINE_BLANK;   /* the kind of the last report line */
    int titled = 0;
    for (uint32_t at = 0; at < length;) {
        const char* s = report + at;
        uint32_t n = 0;
        while (at + n < length && s[n] != '\n') ++n;
        at += n + (at + n < length);
        while (n && (s[n - 1] == '\r' || s[n - 1] == ' ')) --n;
        if (!n) continue;
        uint32_t indent = 0;
        while (indent < n && s[indent] == ' ') ++indent;
        const char* body = s + indent;
        const uint32_t body_n = n - indent;

        if (!titled && !indent && starts(s, n, "ipinfo: ")) {
            info->target = s + 8; info->target_length = (uint16_t)(n - 8);
            titled = 1;
            continue;
        }
        titled = 1;
        if (!indent) {
            if (contains(s, n, " DNS questions, ")) {
                info->footer = s; info->footer_length = (uint16_t)n;
                continue;
            }
            heading(&l, s, n);
            previous = IPINFO_LINE_HEAD;
            continue;
        }
        if (!info->sections)    /* the name and its addresses, before any heading */
            head(&l, info->target ? info->target : "ipinfo", info->target ? info->target_length : 6, "DNS", 3);

        if (indent >= 14 && (previous == IPINFO_LINE_FIELD || previous == IPINFO_LINE_MORE)) {
            wrapped(&l, IPINFO_LINE_MORE, more_tone(body, body_n), 0, 0, 0, body, body_n);
            previous = IPINFO_LINE_MORE;
            continue;
        }
        if (indent == 2) {
            uint32_t colon = 0;
            while (colon < body_n && colon < 40 && body[colon] != ':' && body[colon] != ',') ++colon;
            if (colon && colon < body_n && body[colon] == ':' && (colon + 1 == body_n || body[colon + 1] == ' ')) {
                const char* value = body + colon + 1;
                uint32_t value_n = body_n - colon - 1;
                trim(&value, &value_n);
                if (!value_n) {
                    wrapped(&l, IPINFO_LINE_LIST, IPINFO_TONE_NORMAL, 0, 0, 0, body, colon);
                    previous = IPINFO_LINE_LIST;
                } else if (colon > IPINFO_LABEL_COLUMNS) {
                    /* a label too long for its column ("Certificates (CAA): ...") stays a sentence */
                    wrapped(&l, IPINFO_LINE_TEXT, IPINFO_TONE_NORMAL, 0, 0, 0, body, body_n);
                    previous = IPINFO_LINE_TEXT;
                } else {
                    wrapped(&l, IPINFO_LINE_FIELD, field_tone(body, colon, value, value_n), 0,
                            body, colon, value, value_n);
                    previous = IPINFO_LINE_FIELD;
                }
                continue;
            }
            wrapped(&l, IPINFO_LINE_TEXT, IPINFO_TONE_MUTED, 0, 0, 0, body, body_n);
            previous = IPINFO_LINE_TEXT;
            continue;
        }
        /* list items: 4 columns in; a chain certificate's own failures, 6 */
        const uint8_t level = (uint8_t)(indent >= 6 ? 2 : 1);
        wrapped(&l, IPINFO_LINE_TEXT, level == 2 ? IPINFO_TONE_BAD : IPINFO_TONE_NORMAL, level, 0, 0, body, body_n);
        previous = IPINFO_LINE_TEXT;
    }
    return l.count;
}
