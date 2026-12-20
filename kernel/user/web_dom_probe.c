#include "web_runtime.h"
#include "web_dom_corpus.h"

static void report(const char *label, uint32_t value) {
    char text[64];
    unsigned n = 0, places = 0;
    for (; label[n]; ++n) text[n] = label[n];
    char reversed[10];
    do { reversed[places++] = (char)('0' + value % 10u); value /= 10u; } while (value);
    while (places) text[n++] = reversed[--places];
    text[n++] = '\n';
    kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
                      KOS_SC_STDOUT, (uint32_t)(uintptr_t)text, n);
}

int main(void) {
    int failure = corpus();
    if (failure) { report("WEB DOM FAILURE LINE ", (uint32_t)failure); return 1; }
    uint64_t before, after;
    if (kos_web_now_us(&before)) return 2;
    for (unsigned i = 0; i < 1000; ++i)
        if (parse(sample) != WEB_DOM_OK || !doc.count) return 3;
    if (kos_web_now_us(&after) || after <= before) return 4;
    report("DOM 1000 PARSES US ", (uint32_t)(after - before));
    report("DOM STRUCT BYTES ", sizeof(doc));
    report("DOM SAMPLE BYTES ", sizeof(sample) - 1);
    report("WEB DOM PASS ", doc.count);
    return 0;
}
