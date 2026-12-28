// Ceniza: the command line (see options.h)
#include <stdio.h>
#include <string.h>
#include <kos/gfx3d.h>
#include "options.h"

static uint32_t cz_number(const char* s) {
    uint32_t v = 0;
    if (!*s) return 0;
    while (*s >= '0' && *s <= '9') {
        const uint32_t digit = (uint32_t)(*s++ - '0');
        if (v > (CZ_MAX_W - digit) / 10u) return 0;
        v = v * 10u + digit;
    }
    return *s ? 0u : v;
}

int cz_options_read(cz_options* o, int argc, char** argv) {
    const char* sizes[2];
    int nsizes = 0;
    o->width = CZ_MAX_W;
    o->height = CZ_MAX_H;
    o->mode = KOS_G3D_MODE_AUTO;
    o->explicit_size = 0;
    o->sound = o->music = 1;
    o->bench = 0;
    o->map = 0;
    o->log = 0;
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (strcmp(a, "--nosound") == 0) o->sound = 0;
        else if (strcmp(a, "--nomusic") == 0) o->music = 0;
        else if (strcmp(a, "--software") == 0) o->mode = KOS_G3D_MODE_SOFTWARE;
        else if (strcmp(a, "--hardware") == 0) o->mode = KOS_G3D_MODE_HARDWARE;
        else if (strcmp(a, "--bench") == 0) { o->bench = 1; o->sound = 0; }
        else if (strcmp(a, "-m") == 0 && i + 1 < argc) o->map = argv[++i];
        else if (strcmp(a, "--log") == 0 && i + 1 < argc) o->log = argv[++i];
        else if (nsizes < 2 && a[0] >= '0' && a[0] <= '9') sizes[nsizes++] = a;
        else {
            printf("ceniza: usage: ceniza [WIDTH HEIGHT] [--software | --hardware] [--nosound] [--nomusic] "
                   "[-m MAP] [--bench] [--log FILE]\n");
            return -1;
        }
    }
    if (nsizes == 1) { printf("ceniza: give both WIDTH and HEIGHT\n"); return -1; }
    if (nsizes == 2) {
        o->explicit_size = 1;
        o->width = cz_number(sizes[0]);
        o->height = cz_number(sizes[1]);
        if (o->width < CZ_MIN_W || o->height < CZ_MIN_H || o->width > CZ_MAX_W || o->height > CZ_MAX_H) {
            printf("ceniza: size must be from 160x120 to %ux%u\n", CZ_MAX_W, CZ_MAX_H);
            return -1;
        }
    }
    return 0;
}
