// Ceniza: the camera (see camera.h)
#include "camera.h"

cz_cam cz_camera(const cz_game* g, const cz_view* v) {
    cz_cam c;
    c.x = g->px;
    c.z = g->pz;
    c.yaw = g->yaw;
    c.pitch = 0.0f;
    c.y = CZ_EYE_HEIGHT + g->bob * 0.03f * cz_absf(cz_sinf(g->bob_phase));
    if (v->screen == CZ_SCREEN_TITLE) {
        c.x = g->lv->start_x;
        c.z = g->lv->start_z;
        c.yaw = g->lv->start_yaw + v->time * 0.18f;
        c.y = CZ_EYE_HEIGHT;
    } else if (v->screen == CZ_SCREEN_DEAD) {
        const float t = cz_minf(1.0f, g->state_t / 0.8f);
        c.y = CZ_EYE_HEIGHT - (CZ_EYE_HEIGHT - 0.12f) * t;
        c.pitch = 0.25f * t;
    }
    return c;
}
