// Ceniza: the weapon (see weapon.h)
#include "weapon.h"
#include "lighting.h"
#include "shapes.h"

// A right hand: a palm (in frame h, around the origin, fingers ahead along
// x, its back facing +z) with four fingers curled round a grip and a thumb
static void cz_hand(const cz_xf* h, uint32_t skin, uint32_t sleeve) {
    const uint32_t knuckle = cz_scale_color(skin, 225);
    cz_mbevel(h, 0.0f, 0.0f, 0.0f, 0.04f, 0.045f, 0.018f, 0.012f, skin);                         // palm
    for (int k = 0; k < 4; ++k) {                                                                 // fingers
        const float y = 0.03f - 0.022f * (float)k;
        cz_mcube(h, 0.045f, y, 0.0f, 0.014f, 0.0095f, 0.017f, knuckle);
        cz_mcube(h, 0.058f, y, -0.026f, 0.011f, 0.009f, 0.016f, skin);
    }
    cz_mtube(h, 0.0f, 0.04f, -0.01f, 0.05f, 0.055f, -0.03f, 0.013f, 0.011f, 6, 2, skin);       // thumb
    cz_mtube(h, -0.02f, -0.03f, 0.0f, -0.14f, -0.13f, 0.03f, 0.032f, 0.036f, 6, 0, skin);      // wrist
    cz_mtube(h, -0.1f, -0.1f, 0.022f, -0.45f, -0.38f, 0.1f, 0.05f, 0.06f, 8, 1, sleeve);        // sleeve
}

// The muzzle flash: a hot core and spikes, turned a little every shot
static void cz_flash(const cz_xf* f, float x, float size, float spin) {
    const cz_xf c = cz_turn(f, x, 0.0f, 0.0f, 0, spin);
    cz_mbevel(&c, 0.0f, 0.0f, 0.0f, size * 0.8f, size * 0.8f, size * 0.8f, size * 0.25f, 0xFFF4C0u | CZ_GLOWS);
    cz_mtube(&c, 0.0f, 0.0f, 0.0f, size * 3.2f, 0.0f, 0.0f, size * 0.7f, 0.0f, 5, 0, 0xFFD060u | CZ_GLOWS);
    for (int k = 0; k < 5; ++k) {
        const float a = CZ_TWO_PI * (float)k / 5.0f;
        cz_mtube(&c, 0.0f, 0.0f, 0.0f, size * 0.8f, cz_sinf(a) * size * 2.2f, cz_cosf(a) * size * 2.2f, size * 0.45f,
                 0.0f, 4, 0, 0xFF9020u | CZ_GLOWS);
    }
}

// In view space: x right, y up, -z ahead; the eye at the origin. Local +x of
// the weapon's frame is the barrel
void cz_build_weapon(const cz_game* g, cz_mesh* m) {
    // Turned a little towards the crosshair
    const float turn = -CZ_HALF_PI - 0.08f;
    const float bx = g->bob * 0.010f * cz_sinf(g->bob_phase), by = g->bob * 0.008f * cz_absf(cz_cosf(g->bob_phase));
    const float lower = g->switch_t > 0.15f ? (0.3f - g->switch_t) : g->switch_t;   // down, then up
    const float ox = 0.11f + bx, oy = -0.12f + by - lower * 0.5f + g->recoil * 0.015f;
    const float oz = -0.40f + g->recoil * 0.04f;
    // The floor's light where the player stands, never quite dark, and the flash
    cz_rgb light = cz_light_floor(&g_lm, g->px, g->pz);
    light.r = cz_maxf(light.r * 1.1f, 0.40f);
    light.g = cz_maxf(light.g * 1.1f, 0.38f);
    light.b = cz_maxf(light.b * 1.1f, 0.42f);
    light = cz_dyn_light(light, g->px, 0.5f, g->pz, 0.0f, 0.0f, 0.0f);
    cz_model_begin(m, 0.0f, 0.0f, 0.0f, ox, oy, oz, light);
    const cz_xf at = cz_xf_at(ox, oy, oz, turn);
    const cz_xf f = cz_turn(&at, 0.0f, 0.0f, 0.0f, 2, g->recoil * 0.12f);     // the muzzle kicks up
    const uint32_t skin = 0xB08068, sleeve = 0x3C4230;
    const float spin = g->fire_t * 40.0f;
    if (g->weapon == CZ_WEAPON_PISTOL) {
        const uint32_t steel = 0x2C2E33, black = 0x1A1B1E;
        const float slide_back = g->recoil * 0.025f;
        cz_mbevel(&f, 0.04f - slide_back, 0.0f, 0.0f, 0.09f, 0.021f, 0.018f, 0.006f, steel);     // slide
        for (int k = 0; k < 4; ++k)                                                               // grip lines
            cz_mcube(&f, -0.025f - 0.01f * (float)k - slide_back, 0.002f, 0.0f, 0.0025f, 0.015f, 0.0188f, black);
        cz_mcube(&f, 0.06f - slide_back, 0.017f, 0.009f, 0.022f, 0.006f, 0.0095f, black);       // ejection port
        cz_mtube(&f, 0.1f, 0.0f, 0.0f, 0.135f, 0.0f, 0.0f, 0.009f, 0.009f, 8, 2, 0x45474D);      // barrel
        cz_mtube(&f, 0.13f, 0.0f, 0.0f, 0.1352f, 0.0f, 0.0f, 0.0055f, 0.0055f, 6, 2, 0x050505u | CZ_GLOWS);
        cz_mcube(&f, 0.115f - slide_back, 0.026f, 0.0f, 0.005f, 0.006f, 0.003f, 0x9A9CA2);       // sights
        for (int side = -1; side <= 1; side += 2)
            cz_mcube(&f, -0.035f - slide_back, 0.026f, 0.008f * (float)side, 0.005f, 0.006f, 0.004f, steel);
        cz_mcube(&f, -0.06f, 0.016f, 0.0f, 0.008f, 0.012f, 0.006f, steel);                     // hammer
        cz_mbox(&f, 0.02f, -0.032f, 0.0f, 0.065f, 0.012f, 0.016f, 1.0f, 1.0f, 0.0f, 0x3A3C42);   // frame
        cz_mcube(&f, 0.012f, -0.071f, 0.0f, 0.032f, 0.004f, 0.007f, 0x3A3C42);                  // guard
        cz_mcube(&f, 0.041f, -0.057f, 0.0f, 0.004f, 0.014f, 0.007f, 0x3A3C42);
        cz_mbox(&f, 0.012f, -0.054f, 0.0f, 0.004f, 0.011f, 0.004f, 1.0f, 1.0f, 0.006f, black);   // trigger
        const cz_xf grip = cz_turn(&f, -0.035f, -0.045f, 0.0f, 2, 0.22f);
        cz_mbevel(&grip, 0.0f, -0.04f, 0.0f, 0.026f, 0.05f, 0.0175f, 0.007f, 0x4A3020);
        const cz_xf hand = cz_turn(&grip, -0.012f, -0.05f, 0.026f, 1, 0.0f);
        cz_hand(&hand, skin, sleeve);
        if (g->flash_t > 0.0f) cz_flash(&f, 0.16f, 0.02f, spin);
    } else {
        const uint32_t blued = 0x3C3F46, wood = 0x7A5030, black = 0x0A0A0A;
        // The pump goes back and forth after each shot
        const float k = g->fire_t > 0.0f ? cz_clampf(1.0f - g->fire_t / 0.85f, 0.0f, 1.0f) : 0.0f;
        const float pump = (k > 0.25f && k < 0.85f) ? cz_sinf((k - 0.25f) / 0.6f * CZ_PI) * 0.07f : 0.0f;
        for (int side = -1; side <= 1; side += 2) {
            cz_mtube(&f, -0.03f, 0.0f, 0.017f * (float)side, 0.28f, 0.0f, 0.017f * (float)side, 0.016f, 0.016f, 8, 0,
                     blued);                                                                      // barrels
            cz_mtube(&f, 0.27f, 0.0f, 0.017f * (float)side, 0.2805f, 0.0f, 0.017f * (float)side, 0.0105f, 0.0105f, 6,
                     2, black | CZ_GLOWS);
        }
        cz_mcube(&f, 0.12f, 0.017f, 0.0f, 0.15f, 0.004f, 0.005f, blued);                         // rib
        cz_mcube(&f, 0.265f, 0.024f, 0.0f, 0.004f, 0.004f, 0.004f, 0xC8A040);                    // bead
        cz_mtube(&f, 0.0f, -0.032f, 0.0f, 0.24f, -0.032f, 0.0f, 0.016f, 0.016f, 8, 2, blued);   // magazine
        cz_mtube(&f, 0.03f - pump, -0.034f, 0.0f, 0.15f - pump, -0.034f, 0.0f, 0.029f, 0.029f, 8, 3, wood);
        for (int r = 0; r < 3; ++r)                                                               // grooves
            cz_mtube(&f, 0.055f + 0.03f * (float)r - pump, -0.034f, 0.0f, 0.062f + 0.03f * (float)r - pump, -0.034f,
                     0.0f, 0.0305f, 0.0305f, 8, 0, cz_scale_color(wood, 150));
        cz_mbevel(&f, -0.1f, -0.012f, 0.0f, 0.07f, 0.036f, 0.033f, 0.01f, 0x4A4D55);             // receiver
        cz_mcube(&f, -0.09f, 0.005f, 0.026f, 0.025f, 0.01f, 0.009f, black);                      // port
        cz_mcube(&f, -0.12f, -0.058f, 0.0f, 0.028f, 0.004f, 0.007f, 0x34363C);                   // guard
        cz_mbox(&f, -0.125f, -0.054f, 0.0f, 0.004f, 0.01f, 0.004f, 1.0f, 1.0f, 0.005f, black);
        const cz_xf stock = cz_turn(&f, -0.17f, -0.02f, 0.0f, 2, 0.14f);
        cz_mbox(&stock, -0.1f, -0.02f, 0.0f, 0.11f, -0.036f, 0.026f, 1.0f, 0.8f, 0.0f, wood);
        const cz_xf right = cz_turn(&stock, -0.02f, -0.06f, 0.03f, 2, 0.35f);
        cz_hand(&right, skin, sleeve);
        // The other hand holds the pump from below: fingers round its left
        // side, the thumb on its right, the arm down to the left
        const float hx = 0.09f - pump;
        cz_mbevel(&f, hx, -0.07f, -0.004f, 0.045f, 0.016f, 0.03f, 0.01f, skin);
        for (int j = 0; j < 4; ++j)
            cz_mcube(&f, hx - 0.03f + 0.02f * (float)j, -0.042f, -0.031f, 0.0085f, 0.02f, 0.01f, skin);
        cz_mtube(&f, hx - 0.02f, -0.055f, 0.022f, hx + 0.035f, -0.04f, 0.03f, 0.01f, 0.009f, 6, 2, skin);
        cz_mtube(&f, hx - 0.02f, -0.075f, -0.01f, hx - 0.17f, -0.2f, -0.1f, 0.03f, 0.036f, 6, 0, skin);
        cz_mtube(&f, hx - 0.13f, -0.17f, -0.08f, hx - 0.42f, -0.4f, -0.24f, 0.05f, 0.06f, 8, 1, sleeve);
        if (g->flash_t > 0.0f) cz_flash(&f, 0.3f, 0.03f, spin);
    }
}
