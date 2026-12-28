// Ceniza: --bench (see bench.h)
#include <stdio.h>
#include "bench.h"

int cz_bench(cz_screen* s, cz_game* g) {
    uint32_t total = 0, draw = 0, present = 0, quads = 0;
    const uint32_t frames = 200, t_start = kos_uptime_us();
    for (uint32_t i = 0; i < frames; ++i) {
        g->yaw = g->lv->start_yaw + (float)i * 0.01f;
        const cz_view view = { s->width, s->height, CZ_SCREEN_PLAY, (float)i / 30.0f, 0, "", 0, kos_uptime_us };
        cz_render_stats st;
        int32_t r = cz_render_frame(&s->ctx, g, &s->atlas, &view, &st);
        const uint32_t t0 = kos_uptime_us();
        if (r == KOS_GFX_OK) r = kos_g3d_present(&s->ctx, s->window);
        present += kos_uptime_us() - t0;
        if (r != KOS_GFX_OK) {
            if (r == KOS_GFX_E_DEVICE_LOST) s->device_lost = 1;
            printf("ceniza: bench: error %d\n", r);
            return 1;
        }
        ++s->presented;
        total += st.total_us;
        draw += st.draw_us;
        quads += st.world_quads + st.thing_quads + st.hud_quads;
    }
    const uint32_t all = kos_uptime_us() - t_start;
    printf("ceniza: bench %ux%u %s: %u fps; per frame %u us: render %u us (gfx3d %u, game side %u), present %u us, "
           "%u quads\n", s->width, s->height, s->renderer, (uint32_t)((uint64_t)frames * 1000000u / all), all / frames,
           total / frames, draw / frames, (total - draw) / frames, present / frames, quads / frames);
    return 0;
}
