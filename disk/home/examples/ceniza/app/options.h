// Ceniza: the command line.
#ifndef CZ_OPTIONS_H
#define CZ_OPTIONS_H

#include <stdint.h>
#include <kos/gfx3d.h>

// The bounded protected 3D target and the ordinary small window.
#define CZ_MAX_W KOS_USER_G3D_MAX_WIDTH
#define CZ_MAX_H KOS_USER_G3D_MAX_HEIGHT
#define CZ_SMALL_W 320u
#define CZ_SMALL_H 240u
#define CZ_MIN_W 160u
#define CZ_MIN_H 120u

typedef struct cz_options {
    uint32_t width, height;
    uint32_t mode;              // KOS_G3D_MODE_*: who draws
    int sound, music, bench, explicit_size;
    const char* map;            // a file, or 0: the built-in level
    const char* log;            // explicit optional frame summary
} cz_options;

// 0, or -1 with the reason printed
int cz_options_read(cz_options* o, int argc, char** argv);

#endif
