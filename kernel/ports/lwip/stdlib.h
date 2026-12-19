#pragma once
// netif_find() only needs decimal digits from an interface index.
static inline int atoi(const char *s) {
    unsigned n = 0;
    while (*s >= '0' && *s <= '9' && n < 256)
        n = n * 10u + (unsigned)(*s++ - '0');
    return (int)(n > 255 ? 255 : n);
}
