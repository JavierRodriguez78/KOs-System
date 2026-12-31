/* Host test for kernel/user/logs_view.c: parsing the journal's lines, the
   level and type of each, boots, filters and counts. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "logs_view.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

static const char sample[] =
    "--- KOs boot 2026-12-31 11:51:27 (RTC) ---\n"
    "[     0.100] Starting service: CPUADAPT\n"
    "[     0.130] UserService started: root + user created\n"
    "[     0.290] NetworkManager: DHCP lease from: 10.0.2.2\n"
    "[     0.370]   IP: 10.0.2.15\n"
    "[     0.400] FilesystemService: ready\n"
    "[     0.500] ServiceManager thread startup [FAIL]\n"
    "[     0.510] WINMAN: no mouse IRQ packets yet; polling fallback active\n"
    "[     0.520] audio: no output device; programs see 0 devices\n"
    "[     0.530] CPU experience store: open (/var/lib/cpuadapt)\n"
    "[     0.540] BOOT STAGE: Complete\r\n"
    "\n"
    "--- journal: 3 lines lost (ring full) ---\n"
    "a line of another shape\n"
    "--- KOs boot 2026-12-31 11:53:09 (RTC) ---\n"
    "[  1234.567] vfat-write: FAIL\n"
    "[     2.000] Using the default settings\n";

static const logs_entry* find_text(const logs_book* b, const char* text) {
    const size_t n = strlen(text);
    for (uint32_t i = 0; i < b->count; ++i)
        if (b->entries[i].text_length == n && memcmp(b->entries[i].text, text, n) == 0) return &b->entries[i];
    return NULL;
}

int main(void) {
    logs_entry entries[64];
    logs_book book;
    memset(&book, 0, sizeof book);
    book.entries = entries;
    book.capacity = 64;
    CHECK(logs_parse(&book, sample, sizeof sample - 1) == 16);
    CHECK(book.boots == 2 && book.dropped == 0);
    CHECK(book.boot_date_length[0] == 19 && memcmp(book.boot_date[0], "2026-12-31 11:51:27", 19) == 0);
    CHECK(memcmp(book.boot_date[1], "2026-12-31 11:53:09", 19) == 0);

    const logs_entry* e = &entries[0];
    CHECK(e->boot_mark && e->boot == 1 && !e->has_time && e->type == LOGS_TYPE_KERNEL);
    e = find_text(&book, "Starting service: CPUADAPT");
    CHECK(e && e->has_time && e->ms == 100 && e->level == LOGS_INFO && e->type == LOGS_TYPE_CPU && e->boot == 1);
    e = find_text(&book, "UserService started: root + user created");
    CHECK(e && e->type == LOGS_TYPE_USERS);
    e = find_text(&book, "IP: 10.0.2.15");                 /* the indent is not the message */
    CHECK(e && e->type == LOGS_TYPE_NETWORK && e->ms == 370);
    e = find_text(&book, "FilesystemService: ready");
    CHECK(e && e->type == LOGS_TYPE_FILES && e->level == LOGS_INFO);
    e = find_text(&book, "ServiceManager thread startup [FAIL]");
    CHECK(e && e->level == LOGS_ERROR && e->type == LOGS_TYPE_SERVICES);
    e = find_text(&book, "WINMAN: no mouse IRQ packets yet; polling fallback active");
    CHECK(e && e->level == LOGS_WARN && e->type == LOGS_TYPE_DESKTOP);
    e = find_text(&book, "audio: no output device; programs see 0 devices");
    CHECK(e && e->level == LOGS_WARN && e->type == LOGS_TYPE_AUDIO);
    e = find_text(&book, "CPU experience store: open (/var/lib/cpuadapt)");
    CHECK(e && e->type == LOGS_TYPE_CPU);
    e = find_text(&book, "BOOT STAGE: Complete");           /* \r is not kept */
    CHECK(e && e->type == LOGS_TYPE_KERNEL);
    e = find_text(&book, "--- journal: 3 lines lost (ring full) ---");
    CHECK(e && e->type == LOGS_TYPE_JOURNAL && e->level == LOGS_WARN && !e->has_time);
    e = find_text(&book, "a line of another shape");
    CHECK(e && !e->has_time && e->type == LOGS_TYPE_OTHER && e->level == LOGS_INFO && e->boot == 1);
    e = find_text(&book, "vfat-write: FAIL");
    CHECK(e && e->boot == 2 && e->ms == 1234567 && e->level == LOGS_ERROR && e->type == LOGS_TYPE_FILES);
    e = find_text(&book, "Using the default settings");     /* "fault" only as a word */
    CHECK(e && e->level == LOGS_INFO);

    /* Levels from words */
    CHECK(logs_classify_level("Thing denied", 12) == LOGS_ERROR);
    CHECK(logs_classify_level("now ready", 9) == LOGS_INFO);
    CHECK(logs_classify_level("Service disabled: TIME", 22) == LOGS_WARN);
    CHECK(logs_classify_type("Keyboard thread started", 23) == LOGS_TYPE_DESKTOP);
    CHECK(logs_classify_type("Threaded shell created", 22) == LOGS_TYPE_DESKTOP);
    CHECK(logs_classify_type("SMP: 2 of 2 CPUs online", 23) == LOGS_TYPE_CPU);

    /* Filters */
    uint32_t sel[64];
    logs_filter f;
    logs_filter_clear(&f);
    CHECK(logs_select(&book, &f, sel, 64) == book.count);
    f.min_level = LOGS_ERROR;
    CHECK(logs_select(&book, &f, sel, 64) == 2);
    f.min_level = LOGS_WARN;
    CHECK(logs_select(&book, &f, sel, 64) == 5);
    f.boot = 2;
    CHECK(logs_select(&book, &f, sel, 64) == 1);
    logs_filter_clear(&f);
    f.type = LOGS_TYPE_NETWORK;
    CHECK(logs_select(&book, &f, sel, 64) == 2);
    logs_filter_clear(&f);
    strcpy(f.search, "dhcp LEASE");
    CHECK(logs_select(&book, &f, sel, 64) == 1 && entries[sel[0]].ms == 290);
    strcpy(f.search, "nothing like it");
    CHECK(logs_select(&book, &f, sel, 64) == 0);
    CHECK(logs_select(&book, &f, sel, 0) == 0);

    /* Counts */
    uint32_t counts[LOGS_TYPES][LOGS_LEVELS];
    logs_count(&book, 0, counts);
    CHECK(counts[LOGS_TYPE_FILES][LOGS_ERROR] == 1 && counts[LOGS_TYPE_FILES][LOGS_INFO] == 1);
    CHECK(counts[LOGS_TYPE_KERNEL][LOGS_INFO] == 3);
    logs_count(&book, 2, counts);
    CHECK(counts[LOGS_TYPE_KERNEL][LOGS_INFO] == 1 && counts[LOGS_TYPE_FILES][LOGS_ERROR] == 1);

    /* Names */
    CHECK(logs_level_parse("warn") == LOGS_WARN && logs_level_parse("ERR") == LOGS_ERROR);
    CHECK(logs_level_parse("all") == LOGS_INFO && logs_level_parse("x") == -1 && logs_level_parse("") == -1);
    CHECK(logs_type_parse("net") == LOGS_TYPE_NETWORK && logs_type_parse("Desk") == LOGS_TYPE_DESKTOP);
    CHECK(logs_type_parse("fs") == LOGS_TYPE_FILES && logs_type_parse("zzz") == -1);
    char t[16];
    CHECK(logs_format_time(1234567, t) == 8 && strcmp(t, "1234.567") == 0);
    CHECK(logs_format_time(5, t) == 5 && strcmp(t, "0.005") == 0);

    /* A full book keeps the newest lines */
    logs_entry few[4];
    logs_book small;
    memset(&small, 0, sizeof small);
    small.entries = few;
    small.capacity = 4;
    static const char many[] = "one\ntwo\nthree\nfour\nfive\nsix\n";
    logs_parse(&small, many, sizeof many - 1);
    CHECK(small.count <= 4 && small.dropped + small.count == 6);
    CHECK(small.count && small.entries[small.count - 1].text_length == 3 && memcmp(small.entries[small.count - 1].text, "six", 3) == 0);

    /* Lines longer than a message can be, and no lines at all */
    char* big = malloc(70000 + 2);
    memset(big, 'x', 70000);
    big[70000] = '\n';
    big[70001] = 0;
    CHECK(logs_parse(&book, big, 70001) == 1 && book.entries[0].text_length == 0xFFFF);
    free(big);
    CHECK(logs_parse(&book, "", 0) == 0 && book.boots == 0);

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("logs_view_test: all passed\n");
    return 0;
}
