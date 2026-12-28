/* Options and large-window negotiation with a fake desktop, real libgfx3d. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "app/options.h"
#include "app/screen.h"

static kos_gfx_window_desc_t last;
static unsigned opens, closes, queried;
static int unavailable, bad_resize;
static uint32_t resize_w, resize_h;

static void reset(void) {
    memset(&last, 0, sizeof(last));
    opens = closes = queried = unavailable = bad_resize = 0;
    resize_w = 600;
    resize_h = 440;
}

int32_t kos_gfx_open(const kos_gfx_window_desc_t* d, kos_gfx_window_t* out) {
    last = *d;
    ++opens;
    if (d->flags && unavailable) return KOS_GFX_E_UNAVAILABLE;
    *out = 17;
    return KOS_GFX_OK;
}

int32_t kos_gfx_next_event(kos_gfx_window_t h, kos_gfx_event_t* ev, uint32_t ms) {
    assert(h == 17 && ms == 2000);
    ++queried;
    memset(ev, 0, sizeof(*ev));
    ev->type = KOS_GFX_EVENT_RESIZE;
    ev->key = bad_resize ? CZ_MAX_W + 1 : resize_w;
    ev->text = resize_h;
    return 1;
}

int32_t kos_gfx_close(kos_gfx_window_t h) {
    assert(h == 17);
    ++closes;
    return KOS_GFX_OK;
}

static cz_screen screen;
int main(void) {
    cz_options opts;
    char* def[] = {"ceniza"};
    assert(cz_options_read(&opts, 1, def) == 0);
    assert(opts.width == 640 && opts.height == 480 && opts.mode == KOS_G3D_MODE_AUTO && !opts.explicit_size && !opts.log);
    reset();
    assert(cz_screen_open(&screen, &opts) == 0);
    assert(last.flags == KOS_GFX_WINDOW_MAXIMIZED && last.width == 640 && last.height == 480);
    assert(screen.width == 600 && screen.height == 440 && !strcmp(screen.renderer, "CPU") && queried == 1);
    cz_screen_close(&screen);
    assert(opens == 1 && closes == 1);

    // Default request retries the original small window when unavailable.
    reset();
    unavailable = 1;
    assert(cz_screen_open(&screen, &opts) == 0);
    assert(last.flags == 0 && screen.width == 320 && screen.height == 240 && opens == 2 && queried == 0);
    cz_screen_close(&screen);
    assert(closes == 1);

    // An invalid resize must close its handle before falling back.
    reset();
    bad_resize = 1;
    assert(cz_screen_open(&screen, &opts) == 0);
    assert(opens == 2 && closes == 1 && last.flags == 0);
    cz_screen_close(&screen);
    assert(closes == 2);

    char* small[] = {"ceniza", "320", "240", "--software"};
    assert(cz_options_read(&opts, 4, small) == 0 && opts.explicit_size && opts.mode == KOS_G3D_MODE_SOFTWARE);
    reset();
    assert(cz_screen_open(&screen, &opts) == 0 && last.flags == 0 && queried == 0);
    cz_screen_close(&screen);

    char* large[] = {"ceniza", "640", "480", "--hardware"};
    assert(cz_options_read(&opts, 4, large) == 0 && opts.explicit_size && opts.mode == KOS_G3D_MODE_HARDWARE);
    reset();
    resize_w = 640; resize_h = 480;
    // A forced GPU with no ready device fails and releases its window.
    assert(cz_screen_open(&screen, &opts) != 0 && opens == 1 && closes == 1);
    reset();
    unavailable = 1;
    // Explicit size is not silently overridden.
    assert(cz_screen_open(&screen, &opts) != 0 && opens == 1 && closes == 0);

    char* log[] = {"ceniza", "--log", "/home/users/0/cz.txt"};
    assert(cz_options_read(&opts, 3, log) == 0 && !strcmp(opts.log, log[2]));
    char* too_wide[] = {"ceniza", "641", "480"};
    char* too_tall[] = {"ceniza", "640", "481"};
    char* overflow[] = {"ceniza", "4294967936", "480"};
    char* suffix[] = {"ceniza", "640abc", "480"};
    assert(cz_options_read(&opts, 3, too_wide) != 0);
    assert(cz_options_read(&opts, 3, too_tall) != 0);
    assert(cz_options_read(&opts, 3, overflow) != 0);
    assert(cz_options_read(&opts, 3, suffix) != 0);
    puts("ceniza options, bounded resize, fallback and cleanup: PASS");
    return 0;
}
