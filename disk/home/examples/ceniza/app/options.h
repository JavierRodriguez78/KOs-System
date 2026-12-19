// Ceniza: the command line.
#ifndef CZ_OPTIONS_H
#define CZ_OPTIONS_H

#include <stdint.h>

// The largest window of a Ring 3 program
#define CZ_MAX_W 320
#define CZ_MAX_H 240

typedef struct cz_options {
    uint32_t width, height;
    uint32_t mode;              // KOS_G3D_MODE_*: who draws
    int sound, music, bench;
    const char* map;            // a file, or 0: the built-in level
} cz_options;

// 0, or -1 with the reason printed
int cz_options_read(cz_options* o, int argc, char** argv);

#endif
