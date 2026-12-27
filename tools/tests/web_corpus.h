/* Shared by web_corpus_test.c and web_corpus_net.c (#173). Standard types
 * only: the two halves see different <stdint.h> headers. */
#ifndef KOS_WEB_CORPUS_H
#define KOS_WEB_CORPUS_H
#include <stddef.h>

enum expect { ANY, OK, BAD, LIMIT };

extern unsigned cases, failures;
extern const char *current;
unsigned below(unsigned n);
double now_s(void);
void timed(double start);

#define FAIL(...) do { ++failures; fprintf(stderr, "FAIL %s: ", current); \
                       fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)

int corpus_net_init(void);
void corpus_http(const unsigned char *bytes, size_t length, enum expect expect);
void corpus_url(const char *text, size_t length, enum expect expect);
void corpus_url_lines(char *text, size_t length);
void corpus_net_generated(char *big, size_t cap);
#endif
