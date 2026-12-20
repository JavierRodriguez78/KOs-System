#include <stdio.h>
#include "../../kernel/user/web_dom_corpus.h"

int main(void) {
    int failed = corpus();
    if (failed) {
        fprintf(stderr, "DOM corpus failed at fixture line %d (count=%u, pool=%u)\n",
                failed, (unsigned)doc.count, (unsigned)doc.used);
        return 1;
    }
    unsigned random = 0x1234;
    const char chars[] = "<>=/!-#;0123456789abpimgscript\"' \n";
    for (unsigned attempt = 0; attempt < 12000; ++attempt) {
        const unsigned n = attempt % 251u;
        for (unsigned i = 0; i < n; ++i) {
            random = random * 1664525u + 1013904223u;
            input[i] = (uint8_t)chars[(random >> 16) % (sizeof(chars)-1)];
        }
        enum web_dom_result r = web_dom_parse(input, n, &doc);
        if (r != WEB_DOM_OK) {
            if (doc.count || doc.used) return 2;
            continue;
        }
        for (unsigned i = 1; i <= doc.count; ++i) {
            struct web_dom_node *node = &doc.nodes[i];
            if (node->parent >= i || node->first_child > doc.count ||
                node->last_child > doc.count || node->next > doc.count ||
                (node->next && node->next <= i) || node->text >= doc.used ||
                node->href >= doc.used || node->src >= doc.used ||
                node->title >= doc.used || node->alt >= doc.used) return 3;
        }
    }
    puts("Web DOM corpus and 12000 bounded tokenizer inputs: PASS");
    return 0;
}
