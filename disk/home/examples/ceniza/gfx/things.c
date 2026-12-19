// Ceniza: the things in the world (see things.h)
#include "things.h"
#include "lighting.h"
#include "shapes.h"
#include "world.h"

#define CZ_NEAR_MODELS 8.0f         // monsters farther away are drawn with a few boxes

// A box placed at local (lx ahead, ly up, lz to the right) of a thing at
// (x, z) facing yaw
static void cz_part(cz_mesh* m, float x, float z, float yaw, float lx, float ly, float lz,
                    float hx, float hy, float hz, uint32_t color, cz_rgb light) {
    const float c = cz_cosf(yaw), s = cz_sinf(yaw);
    cz_box(m, x + lx * c - lz * s, ly, z + lx * s + lz * c, hx, hy, hz, yaw, color, light);
}

static void cz_rondador_far(cz_mesh* m, const cz_enemy* e, cz_rgb light) {
    const int dead = e->state == CZ_AI_DEAD;
    const float sq = dead ? cz_maxf(0.18f, 1.0f - e->dead_t * 2.5f) : 1.0f;
    uint32_t skin = 0x6B5A70, dark = 0x3A2E40;
    if (e->hurt_t > 0.0f) { skin = cz_mix(skin, 0xFFFFFF, 150); dark = cz_mix(dark, 0xFFFFFF, 150); }
    if (dead) { skin = cz_scale_color(skin, 170); dark = cz_scale_color(dark, 170); }
    const float step = dead ? 0.0f : cz_sinf(e->anim) * 0.08f;
    const float reach = (!dead && e->state == CZ_AI_ATTACK) ? 0.1f : 0.0f;
    const float hunch = dead ? 0.0f : 0.02f * cz_sinf(e->anim * 0.5f);
    const float arm = 0.12f + reach + (dead ? 0.0f : cz_sinf(e->anim + 1.5f) * 0.03f);
    const float x = e->x, z = e->z, yaw = e->yaw;
    cz_part(m, x, z, yaw, step, 0.14f * sq, -0.1f, 0.06f, 0.14f * sq, 0.05f, dark, light);        // legs
    cz_part(m, x, z, yaw, -step, 0.14f * sq, 0.1f, 0.06f, 0.14f * sq, 0.05f, dark, light);
    cz_part(m, x, z, yaw, -0.02f, (0.42f + hunch) * sq, 0.0f, 0.14f, 0.16f * sq, 0.16f, skin, light);   // body
    cz_part(m, x, z, yaw, 0.12f, (0.62f + hunch) * sq, 0.0f, 0.09f, 0.08f * sq, 0.09f, dark, light);    // head
    if (!dead) {                                                                                         // eyes
        cz_part(m, x, z, yaw, 0.215f, 0.64f + hunch, -0.04f, 0.012f, 0.015f, 0.02f, 0xFFE040, CZ_GLOW);
        cz_part(m, x, z, yaw, 0.215f, 0.64f + hunch, 0.04f, 0.012f, 0.015f, 0.02f, 0xFFE040, CZ_GLOW);
    }
    cz_part(m, x, z, yaw, arm, 0.40f * sq, -0.21f, 0.16f, 0.04f * sq, 0.04f, skin, light);            // arms
    cz_part(m, x, z, yaw, arm, 0.40f * sq, 0.21f, 0.16f, 0.04f * sq, 0.04f, skin, light);
}

static void cz_centinela_far(cz_mesh* m, const cz_enemy* e, cz_rgb light) {
    const int dead = e->state == CZ_AI_DEAD;
    const float sq = dead ? cz_maxf(0.2f, 1.0f - e->dead_t * 2.0f) : 1.0f;
    uint32_t metal = 0x7A7F88, dark = 0x3C4048;
    if (e->hurt_t > 0.0f) { metal = cz_mix(metal, 0xFFFFFF, 150); dark = cz_mix(dark, 0xFFFFFF, 150); }
    if (dead) { metal = cz_scale_color(metal, 150); dark = cz_scale_color(dark, 150); }
    const float bob = dead ? 0.0f : 0.03f * cz_sinf(e->anim * 1.3f);
    // The core glows brighter as the next shot comes
    const int charge = dead ? 0 : cz_clampi((int)((1.0f - e->attack_t) * 200.0f), 0, 200);
    const uint32_t core = dead ? 0x302010 : cz_mix(0xA04010, 0xFFD080, charge);
    const cz_rgb glow = dead ? light : CZ_GLOW;
    const float x = e->x, z = e->z, yaw = e->yaw;
    cz_part(m, x, z, yaw, 0.0f, 0.12f * sq + bob, 0.0f, 0.16f, 0.05f * sq, 0.16f, dark, light);          // hover base
    cz_part(m, x, z, yaw, 0.0f, (0.45f + bob) * sq, 0.0f, 0.18f, 0.24f * sq, 0.2f, metal, light);        // body
    cz_part(m, x, z, yaw, 0.03f, (0.78f + bob) * sq, 0.0f, 0.12f, 0.08f * sq, 0.12f, metal, light);      // head
    cz_part(m, x, z, yaw, 0.15f, (0.79f + bob) * sq, 0.0f, 0.01f, 0.025f * sq, 0.09f,
            dead ? 0x301010 : 0xFF3030, glow);                                                           // visor
    cz_part(m, x, z, yaw, 0.185f, (0.48f + bob) * sq, 0.0f, 0.01f, 0.07f * sq, 0.07f, core, glow);       // core
    cz_part(m, x, z, yaw, 0.15f, (0.5f + bob) * sq, -0.27f, 0.18f, 0.05f * sq, 0.05f, dark, light);      // cannons
    cz_part(m, x, z, yaw, 0.15f, (0.5f + bob) * sq, 0.27f, 0.18f, 0.05f * sq, 0.05f, dark, light);
}

// A rondador up close: a hunched ghoul. Legs swing at the hips and bend at
// the knees as it walks; its arms reach ahead and slash when it attacks,
// its jaw opens; dead, it falls on its back
static void cz_rondador(cz_mesh* m, const cz_enemy* e, cz_rgb light) {
    const int dead = e->state == CZ_AI_DEAD;
    uint32_t skin = 0x6E5C72, dark = 0x3A2E40, bone = 0xCFC2A6, gums = 0x4A1018;
    if (e->hurt_t > 0.0f) {
        skin = cz_mix(skin, 0xFFFFFF, 150);
        dark = cz_mix(dark, 0xFFFFFF, 150);
    }
    if (dead) {
        skin = cz_scale_color(skin, 170);
        dark = cz_scale_color(dark, 170);
    }
    const float fall = dead ? cz_minf(1.0f, e->dead_t * 3.0f) : 0.0f;
    const float walk = dead ? 0.0f : e->anim;
    const float swing = (!dead && e->state == CZ_AI_ATTACK) ? cz_clampf((1.1f - e->attack_t) / 0.3f, 0.0f, 1.0f) : 0.0f;
    const float slash = cz_sinf(swing * CZ_PI);
    const float hunch = dead ? 0.0f : 0.05f * cz_sinf(e->anim * 0.5f);
    cz_model_begin(m, g_fl.x, g_fl.y, g_fl.z, e->x, 0.4f, e->z, light);
    const cz_xf base = cz_xf_at(e->x, fall * 0.1f, e->z, e->yaw);
    const cz_xf root = cz_turn(&base, -fall * 0.2f, 0.0f, 0.0f, 2, fall * 1.4f);

    for (int side = -1; side <= 1; side += 2) {           // legs
        const float phase = walk + (side > 0 ? CZ_PI : 0.0f);
        const float hip_a = dead ? 0.25f + 0.1f * (float)side : cz_sinf(phase) * 0.45f;
        const float knee_a = dead ? -0.5f : -(0.25f + 0.55f * cz_maxf(0.0f, cz_cosf(phase)));
        const cz_xf hip = cz_turn(&root, 0.0f, 0.31f, 0.085f * (float)side, 2, hip_a);
        cz_mtube(&hip, 0.0f, 0.0f, 0.0f, 0.035f, -0.15f, 0.0f, 0.055f, 0.042f, 6, 0, dark);
        const cz_xf knee = cz_turn(&hip, 0.035f, -0.15f, 0.0f, 2, knee_a);
        cz_mtube(&knee, 0.0f, 0.0f, 0.0f, -0.02f, -0.14f, 0.0f, 0.042f, 0.03f, 6, 0, dark);
        const cz_xf ankle = cz_turn(&knee, -0.02f, -0.14f, 0.0f, 2, -knee_a - hip_a);
        cz_mbox(&ankle, 0.035f, -0.015f, 0.0f, 0.065f, 0.018f, 0.038f, 0.7f, 0.9f, 0.0f, dark);
    }
    cz_mbox(&root, -0.01f, 0.31f, 0.0f, 0.085f, 0.05f, 0.12f, 1.0f, 1.0f, 0.0f, dark);          // hips

    const cz_xf spine = cz_turn(&root, -0.02f, 0.32f, 0.0f, 2, -(0.38f + hunch + slash * 0.25f));
    cz_mbox(&spine, 0.0f, 0.14f, 0.0f, 0.1f, 0.14f, 0.13f, 1.15f, 1.3f, 0.02f, skin);          // chest
    for (int k = 0; k < 3; ++k) {
        cz_mcube(&spine, 0.105f + 0.007f * (float)k, 0.07f + 0.055f * (float)k, 0.0f, 0.008f, 0.009f,
                 0.12f + 0.02f * (float)k, dark);                                                 // ribs
        cz_mbox(&spine, -0.11f - 0.006f * (float)k, 0.06f + 0.07f * (float)k, 0.0f, 0.022f, 0.022f, 0.018f,
                1.0f, 1.0f, -0.03f, bone);                                                         // spine
    }

    const float jaw_open = dead ? 0.6f : 0.12f + 0.06f * cz_sinf(e->anim * 2.0f) + 0.55f * slash;
    const cz_xf head = cz_turn(&spine, 0.04f, 0.28f, 0.0f, 2, 0.45f + hunch);
    cz_mtube(&head, -0.02f, -0.03f, 0.0f, 0.01f, 0.06f, 0.0f, 0.05f, 0.04f, 6, 0, skin);        // neck
    cz_mbevel(&head, 0.05f, 0.1f, 0.0f, 0.085f, 0.068f, 0.078f, 0.026f, dark);                  // skull
    cz_mcube(&head, 0.12f, 0.135f, 0.0f, 0.02f, 0.013f, 0.072f, cz_scale_color(dark, 200));     // brow
    if (!dead)
        for (int side = -1; side <= 1; side += 2)
            cz_mcube(&head, 0.137f, 0.108f, 0.034f * (float)side, 0.01f, 0.012f, 0.017f, 0xFFE040u | CZ_GLOWS);
    cz_mcube(&head, 0.08f, 0.045f, 0.0f, 0.05f, 0.012f, 0.05f, gums);                            // mouth
    for (int side = -1; side <= 1; side += 2)                                                     // fangs
        cz_mbox(&head, 0.12f, 0.04f, 0.028f * (float)side, 0.008f, -0.018f, 0.007f, 0.2f, 0.2f, 0.0f, bone);
    const cz_xf jaw = cz_turn(&head, 0.0f, 0.05f, 0.0f, 2, -jaw_open);
    cz_mbox(&jaw, 0.075f, -0.02f, 0.0f, 0.065f, 0.017f, 0.058f, 1.0f, 1.0f, 0.0f, skin);

    for (int side = -1; side <= 1; side += 2) {           // arms
        const float sway = dead ? 0.0f : cz_sinf(walk + (side > 0 ? 0.0f : CZ_PI)) * 0.18f;
        const float lift = dead ? 0.35f + 0.25f * (float)side : 0.95f + sway + slash * 1.1f;
        const cz_xf sh = cz_turn(&spine, 0.0f, 0.25f, 0.165f * (float)side, 2, lift);
        const cz_xf arm = cz_turn(&sh, 0.0f, 0.0f, 0.0f, 0, -0.18f * (float)side);
        cz_mbevel(&arm, 0.0f, 0.0f, 0.0f, 0.045f, 0.045f, 0.045f, 0.015f, skin);              // shoulder
        cz_mtube(&arm, 0.0f, 0.0f, 0.0f, 0.0f, -0.16f, 0.0f, 0.038f, 0.03f, 6, 0, skin);
        const cz_xf elbow = cz_turn(&arm, 0.0f, -0.16f, 0.0f, 2, dead ? 0.2f : 0.55f - slash * 0.4f);
        cz_mtube(&elbow, 0.0f, 0.0f, 0.0f, 0.0f, -0.15f, 0.0f, 0.03f, 0.024f, 6, 0, skin);
        cz_mbox(&elbow, 0.0f, -0.17f, 0.0f, 0.02f, 0.025f, 0.035f, 1.0f, 1.0f, 0.0f, skin);     // hand
        for (int k = -1; k <= 1; ++k)                                                             // claws
            cz_mtube(&elbow, 0.004f, -0.19f, 0.022f * (float)k, 0.03f, -0.26f, 0.026f * (float)k, 0.009f, 0.0f, 4, 0,
                     bone);
    }
}

// A centinela up close: a hovering sentry with a glowing core that charges
// before each shot, a visor, an antenna and two cannons that kick back;
// dead, it drops and tips over
static void cz_centinela(cz_mesh* m, const cz_enemy* e, cz_rgb light, float t) {
    const int dead = e->state == CZ_AI_DEAD;
    uint32_t metal = 0x7A7F88, dark = 0x3C4048, brass = 0x8A6A3A;
    if (e->hurt_t > 0.0f) {
        metal = cz_mix(metal, 0xFFFFFF, 150);
        dark = cz_mix(dark, 0xFFFFFF, 150);
    }
    if (dead) {
        metal = cz_scale_color(metal, 150);
        dark = cz_scale_color(dark, 150);
    }
    const float fall = dead ? cz_minf(1.0f, e->dead_t * 2.5f) : 0.0f;
    const float bob = dead ? 0.0f : 0.03f * cz_sinf(e->anim * 1.3f);
    const int charge = dead ? 0 : cz_clampi((int)((1.0f - e->attack_t) * 200.0f), 0, 200);
    const uint32_t core = dead ? 0x302010u : cz_mix(0xA04010, 0xFFD080, charge) | CZ_GLOWS;
    const uint32_t red = dead ? 0x301010u : 0xFF3030u | CZ_GLOWS;
    const float kick = (!dead && e->state == CZ_AI_ATTACK) ? cz_clampf((e->attack_t - 1.2f) * 2.0f, 0.0f, 1.0f) : 0.0f;
    cz_model_begin(m, g_fl.x, g_fl.y, g_fl.z, e->x, 0.45f, e->z, light);
    const cz_xf base = cz_xf_at(e->x, bob - fall * 0.07f, e->z, e->yaw);
    const cz_xf root = cz_turn(&base, 0.0f, 0.0f, 0.0f, 0, fall * 0.55f);

    if (!dead) {                                          // the thruster's flame
        const uint32_t flame = cz_mix(0x3060FF, 0xA0D0FF, 128 + (int)(100.0f * cz_sinf(t * 23.0f))) | CZ_GLOWS;
        cz_mtube(&root, 0.0f, 0.08f, 0.0f, 0.0f, 0.0f, 0.0f, 0.08f, 0.0f, 6, 0, flame);
    }
    cz_mtube(&root, 0.0f, 0.07f, 0.0f, 0.0f, 0.17f, 0.0f, 0.13f, 0.17f, 8, 3, dark);           // hover base
    cz_mbevel(&root, 0.0f, 0.42f, 0.0f, 0.17f, 0.22f, 0.19f, 0.05f, metal);                     // body
    cz_mtube(&root, 0.0f, 0.27f, 0.0f, 0.0f, 0.31f, 0.0f, 0.2f, 0.2f, 8, 3, dark);              // belt
    for (int side = -1; side <= 1; side += 2)
        cz_mbox(&root, -0.01f, 0.45f, 0.195f * (float)side, 0.13f, 0.14f, 0.02f, 0.85f, 1.0f, 0.0f, dark);
    cz_mtube(&root, 0.16f, 0.45f, 0.0f, 0.205f, 0.45f, 0.0f, 0.085f, 0.085f, 8, 0, brass);     // core ring
    cz_mtube(&root, 0.15f, 0.45f, 0.0f, 0.19f, 0.45f, 0.0f, 0.065f, 0.06f, 8, 2, core);         // core
    cz_mtube(&root, 0.0f, 0.62f, 0.0f, 0.0f, 0.71f, 0.0f, 0.06f, 0.05f, 6, 0, dark);            // neck
    cz_mbevel(&root, 0.02f, 0.77f, 0.0f, 0.12f, 0.075f, 0.12f, 0.035f, metal);                  // head
    cz_mcube(&root, 0.13f, 0.78f, 0.0f, 0.012f, 0.022f, 0.088f, red);                           // visor
    cz_mtube(&root, -0.05f, 0.83f, 0.06f, -0.05f, 0.97f, 0.06f, 0.008f, 0.006f, 4, 0, dark);    // antenna
    cz_mcube(&root, -0.05f, 0.975f, 0.06f, 0.014f, 0.014f, 0.014f,
             (!dead && cz_sinf(t * 6.0f) > 0.0f) ? 0xFF4040u | CZ_GLOWS : 0x502020u);
    for (int side = -1; side <= 1; side += 2) {           // cannons
        cz_mbevel(&root, 0.0f, 0.55f, 0.25f * (float)side, 0.07f, 0.06f, 0.05f, 0.02f, dark);
        const cz_xf gun = cz_turn(&root, -kick * 0.05f, 0.52f, 0.27f * (float)side, 2, kick * 0.15f);
        cz_mtube(&gun, 0.02f, 0.0f, 0.0f, 0.27f, 0.0f, 0.0f, 0.042f, 0.038f, 8, 1, metal);
        cz_mtube(&gun, 0.24f, 0.0f, 0.0f, 0.3f, 0.0f, 0.0f, 0.052f, 0.052f, 8, 0, dark);       // muzzle
        cz_mtube(&gun, 0.24f, 0.0f, 0.0f, 0.285f, 0.0f, 0.0f, 0.034f, 0.034f, 6, 2, core);     // bore
    }
}

static void cz_item_model(cz_mesh* m, const cz_item* it, float t, cz_rgb light) {
    const float spin = t * 1.5f + it->x * 3.0f, y = 0.18f + 0.04f * cz_sinf(t * 3.0f + it->z);
    switch (it->kind) {
        case CZ_ITEM_HEALTH:
            cz_box(m, it->x, y, it->z, 0.12f, 0.08f, 0.12f, spin, 0xE8E8E8, light);
            cz_box(m, it->x, y + 0.085f, it->z, 0.09f, 0.01f, 0.03f, spin, 0xD02020, light);
            cz_box(m, it->x, y + 0.085f, it->z, 0.03f, 0.01f, 0.09f, spin, 0xD02020, light);
            break;
        case CZ_ITEM_BULLETS:
            cz_box(m, it->x, y, it->z, 0.1f, 0.06f, 0.07f, spin, 0xB08A3A, light);
            cz_box(m, it->x, y + 0.065f, it->z, 0.1f, 0.008f, 0.07f, spin, 0x6A5020, light);
            break;
        case CZ_ITEM_SHELLS:
            cz_box(m, it->x, y, it->z, 0.1f, 0.07f, 0.08f, spin, 0xA03020, light);
            cz_box(m, it->x, y, it->z, 0.102f, 0.02f, 0.082f, spin, 0xC8A040, light);
            break;
        case CZ_ITEM_SHOTGUN: {
            const float c = cz_cosf(spin), s = cz_sinf(spin);
            cz_box(m, it->x + 0.06f * c, y, it->z + 0.06f * s, 0.2f, 0.03f, 0.04f, spin, 0x303034, light);
            cz_box(m, it->x - 0.2f * c, y - 0.02f, it->z - 0.2f * s, 0.1f, 0.04f, 0.035f, spin, 0x6A4428, light);
            break;
        }
        case CZ_ITEM_LAMP:
            cz_box(m, it->x, 0.93f, it->z, 0.01f, 0.07f, 0.01f, 0.0f, 0x202020, light);
            cz_box(m, it->x, 0.82f, it->z, 0.07f, 0.05f, 0.07f, 0.0f, 0xFFE6A0, CZ_GLOW);
            break;
        default: break;
    }
}

void cz_build_things(const cz_game* g, const cz_view* v, cz_mesh* m) {
    const cz_level* lv = g->lv;
    for (int i = 0; i < g->nitems; ++i) {
        const cz_item* it = &g->items[i];
        if (it->taken || !g_vis[cz_floori(it->z)][cz_floori(it->x)]) continue;
        cz_item_model(m, it, v->time, cz_thing_light(it->x, 0.3f, it->z));
    }
    for (int i = 0; i < g->nenemies; ++i) {
        const cz_enemy* e = &g->enemies[i];
        const int ex = cz_clampi(cz_floori(e->x), 0, CZ_MAP_MAX - 1), ez = cz_clampi(cz_floori(e->z), 0, CZ_MAP_MAX - 1);
        if (!g_vis[ez][ex]) continue;
        const cz_rgb light = cz_thing_light(e->x, 0.45f, e->z);
        const float dx = e->x - g_fl.x, dz = e->z - g_fl.z;
        const int near = dx * dx + dz * dz < CZ_NEAR_MODELS * CZ_NEAR_MODELS;
        if (e->kind == CZ_ENEMY_RONDADOR) {
            if (near) cz_rondador(m, e, light);
            else cz_rondador_far(m, e, light);
        } else {
            if (near) cz_centinela(m, e, light, v->time);
            else cz_centinela_far(m, e, light);
        }
    }
    for (int i = 0; i < CZ_MAX_SHOTS; ++i) {
        const cz_shot* s = &g->shots[i];
        if (!s->alive) continue;
        cz_box(m, s->x, 0.45f, s->z, 0.075f, 0.075f, 0.075f, v->time * 8.0f, 0xFF6A10, CZ_GLOW);
        cz_box(m, s->x, 0.45f, s->z, 0.06f, 0.09f, 0.06f, -v->time * 8.0f, 0xFFE070, CZ_GLOW);
    }
    for (int i = 0; i < CZ_MAX_PARTICLES; ++i) {
        const cz_particle* p = &g->particles[i];
        if (p->life <= 0.0f) continue;
        const float k = p->life / p->max_life, h = p->size * (0.4f + 0.6f * k);
        cz_box(m, p->x, p->y, p->z, h, h, h, p->x * 7.0f, p->color, CZ_GLOW);
    }
    // The exit: glowing cubes floating over it
    for (int z = 0; z < lv->h; ++z)
        for (int x = 0; x < lv->w; ++x) {
            if (lv->floor[z][x] != CZ_FLOOR_EXIT || !g_vis[z][x]) continue;
            for (int k = 0; k < 3; ++k) {
                const float a = v->time * 1.2f + (float)k * 2.1f;
                cz_box(m, x + 0.5f + 0.22f * cz_cosf(a), 0.3f + 0.2f * (float)k + 0.05f * cz_sinf(v->time * 2.0f + (float)k),
                       z + 0.5f + 0.22f * cz_sinf(a), 0.04f, 0.04f, 0.04f, a, 0x60FFD0, CZ_GLOW);
            }
        }
}
