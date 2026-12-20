#include <stdio.h>
#include "../../kernel/user/web_css_corpus.h"

int main(void) {
    int line = css_corpus();
    if (line) { fprintf(stderr, "CSS corpus failed at fixture line %d\n", line); return 1; }
    unsigned seed = 0x5129u;
    const char chars[] = "{[()]}=;:!#,.\\\n abpadd1/*\"'*>123456789px";
    for (unsigned i = 0; i < 12000; ++i) {
        const unsigned n = i % 251u;
        for (unsigned j = 0; j < n; ++j) {
            seed = seed * 1664525u + 1013904223u;
            scratch[j] = chars[(seed >> 16) % (sizeof(chars)-1)];
        }
        enum web_css_result r = web_css_compute(&doc, (struct web_css_input){0,0},
                                                (struct web_css_input){scratch,n}, &css);
        if (r != WEB_CSS_OK || css.count != doc.count) return 2;
    }
    puts("Web CSS cascade and 12000 bounded tokenizer inputs: PASS");
    return 0;
}
