/* ipinfo's report as screen lines (kernel/docs/networking.md#ipinfo).
 *
 * ipinfo writes its report as text, the same text whatever shows it. This
 * turns that text into sections and fields, and lays them out for a width
 * in characters: the graphical window and the kcurses panel draw the lines
 * it gives. It only reads the text, never changes it, and needs no system
 * calls (tools/tests/ipinfo_view_test.c runs it on the host).
 *
 * The report's own shape is what it reads:
 *   ipinfo: TARGET                   the title (first line)
 *   Heading (source)                 a section, at column 0
 *   Heading: note                    a section that says one thing
 *     Label:      value              a field
 *                 more value         the field's next line (14 columns in)
 *     Label:                         a list heading (Chain:, TXT:, ...)
 *       item                         a list item (4 columns in, or more)
 *   N DNS questions, M ms            the footer (last line)
 * Lines before the first heading are the name's own section. */
#ifndef KOS_IPINFO_VIEW_H
#define KOS_IPINFO_VIEW_H

#ifndef LIBC__STDINT_H
#include <stdint.h>
#endif

enum ipinfo_line_kind {
    IPINFO_LINE_BLANK,      /* between sections */
    IPINFO_LINE_HEAD,       /* a section: text is its title, label its source ("RDAP rdap.arin.net") */
    IPINFO_LINE_FIELD,      /* label and value */
    IPINFO_LINE_MORE,       /* the value goes on: text in the value column */
    IPINFO_LINE_LIST,       /* a list heading inside a section */
    IPINFO_LINE_TEXT,       /* text, indented by level */
};

enum ipinfo_tone {
    IPINFO_TONE_NORMAL,
    IPINFO_TONE_GOOD,       /* a valid certificate, the name among its names */
    IPINFO_TONE_BAD,        /* not valid, expired, the name not among them */
    IPINFO_TONE_WARN,       /* a section that could not answer, or a caveat */
    IPINFO_TONE_MUTED,      /* explanations */
};

#define IPINFO_LABEL_COLUMNS 12u   /* the value column, after the label */

typedef struct {
    uint8_t kind, tone, level;      /* level: TEXT's indent, in steps of 2 columns */
    uint8_t first;                  /* the first screen line of its report line */
    uint16_t label_length, text_length;
    const char* label;
    const char* text;
} ipinfo_line;

typedef struct {
    const char* target; uint16_t target_length;    /* "ipinfo: TARGET" */
    const char* footer; uint16_t footer_length;    /* "N DNS questions, ..." */
    unsigned sections;
    unsigned truncated;                            /* more lines than fit in out[] */
} ipinfo_layout_info;

/* Lays out report[0..length) for `columns` characters (at least 24) into
   out[0..max). Returns the number of lines. Values and text longer than a
   line wrap at a space when they can. */
unsigned ipinfo_layout(const char* report, uint32_t length, unsigned columns,
                       ipinfo_line* out, unsigned max, ipinfo_layout_info* info);

#endif
