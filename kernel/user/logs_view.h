/* The system log as entries (kernel/docs/logs.md).
 *
 * The journal (services/journal_service.cpp) writes /var/log/system.log as
 *   --- KOs boot 2026-12-31 11:51:27 (RTC) ---     one per boot
 *   [     0.290] NetworkManager: DHCP lease ...    uptime, then the message
 *   --- journal: 3 lines lost (ring full) ---      when its ring overflowed
 * This reads that text into entries, gives each a level and a type from its
 * words, and filters and counts them. It only reads the text, never changes
 * it, and makes no system calls (tools/tests/logs_view_test.c runs it on the
 * host). Lines in another shape are kept as they are, without a time. */
#ifndef KOS_LOGS_VIEW_H
#define KOS_LOGS_VIEW_H

#ifndef LIBC__STDINT_H
#include <stdint.h>
#endif

enum logs_level { LOGS_INFO, LOGS_WARN, LOGS_ERROR, LOGS_LEVELS };

enum logs_type {
    LOGS_TYPE_KERNEL, LOGS_TYPE_SERVICES, LOGS_TYPE_FILES, LOGS_TYPE_NETWORK, LOGS_TYPE_DESKTOP,
    LOGS_TYPE_CPU, LOGS_TYPE_AUDIO, LOGS_TYPE_USERS, LOGS_TYPE_JOURNAL, LOGS_TYPE_OTHER, LOGS_TYPES
};

enum { LOGS_MAX_BOOTS = 64, LOGS_SEARCH_MAX = 40 };

typedef struct logs_entry {
    const char* text;        /* the message, without the time; not terminated */
    uint16_t text_length;
    uint8_t level;           /* enum logs_level */
    uint8_t type;            /* enum logs_type */
    uint8_t has_time;
    uint8_t boot_mark;       /* the "--- KOs boot" line itself */
    uint16_t boot;           /* 1.. for the boot it belongs to, 0 before the first mark */
    uint32_t ms;             /* uptime, when has_time */
} logs_entry;

typedef struct logs_book {
    logs_entry* entries;
    uint32_t count, capacity;
    uint32_t dropped;        /* lines past the capacity (the oldest are kept) */
    uint16_t boots;          /* boot marks seen */
    /* Each boot's date as the mark gives it ("2026-12-31 11:51:27") */
    const char* boot_date[LOGS_MAX_BOOTS];
    uint8_t boot_date_length[LOGS_MAX_BOOTS];
} logs_book;

typedef struct logs_filter {
    uint8_t min_level;       /* LOGS_INFO shows every level */
    int8_t type;             /* -1: every type */
    uint16_t boot;           /* 0: every boot */
    char search[LOGS_SEARCH_MAX + 1];   /* "" or text to find, case ignored */
} logs_filter;

/* Reads `length` bytes of log text into book->entries (which the caller
   gives, with its capacity). Returns the number of entries. */
uint32_t logs_parse(logs_book* book, const char* data, uint32_t length);

void logs_filter_clear(logs_filter* f);
int logs_match(const logs_entry* e, const logs_filter* f);
/* The indices of the entries that match, in order; returns how many */
uint32_t logs_select(const logs_book* book, const logs_filter* f, uint32_t* out, uint32_t capacity);
/* Filtered counts and number of matching entries (including boot markers). */
uint32_t logs_count_filtered(const logs_book* book, const logs_filter* filter,
                             uint32_t counts[LOGS_TYPES][LOGS_LEVELS]);

/* Read a bounded tail into scratch, never the active book. The callback
   reports the file size and bytes read for each offset; a negative status
   propagates, a short read/shrink returns LOGS_READ_INCOMPLETE. */
enum { LOGS_READ_INCOMPLETE = -5 };
typedef int32_t (*logs_read_fn)(void* reader, uint32_t offset, char* dst,
                                uint32_t len, uint32_t* file_size);
int32_t logs_read_tail(logs_read_fn read, void* reader, char* scratch,
                       uint32_t capacity, uint32_t chunk, uint32_t* skip, uint32_t* length);

/* Entries per type and level, of one boot (0: all), whatever the other filters */
void logs_count(const logs_book* book, uint16_t boot, uint32_t counts[LOGS_TYPES][LOGS_LEVELS]);

const char* logs_level_name(unsigned level);        /* "INFO", "WARN", "ERROR" */
const char* logs_type_name(unsigned type);          /* "Kernel", "Network", ... */
/* By name or its start, case ignored ("net", "ERR"); -1 when none */
int logs_level_parse(const char* name);
int logs_type_parse(const char* name);

/* 1 when `needle` (terminated) is in text[0..n), case ignored */
int logs_contains(const char* text, uint32_t n, const char* needle);
/* "12.345" (seconds.milliseconds), into out (at least 12 bytes); returns its length */
uint32_t logs_format_time(uint32_t ms, char* out);

/* How a message is classified (exposed for the tests) */
uint8_t logs_classify_level(const char* text, uint32_t n);
uint8_t logs_classify_type(const char* text, uint32_t n);

#endif
