// Ceniza: text and the HUD (see hud.h)
#include "hud.h"
#include "render.h"

// 5x7 glyphs, bit 4 is the left column, for ' ' (32) to 'Z' (90)
static const uint8_t k_font[59][7] = {
    { 0, 0, 0, 0, 0, 0, 0 },                                  // ' '
    { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 },             // !
    { 0x0A, 0x0A, 0, 0, 0, 0, 0 },                            // "
    { 0x0A, 0x1F, 0x0A, 0x0A, 0x1F, 0x0A, 0 },                // #
    { 0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04 },             // $
    { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 },             // %
    { 0x0C, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0D },             // &
    { 0x04, 0x04, 0, 0, 0, 0, 0 },                            // '
    { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 },             // (
    { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 },             // )
    { 0, 0x0A, 0x04, 0x1F, 0x04, 0x0A, 0 },                   // *
    { 0, 0x04, 0x04, 0x1F, 0x04, 0x04, 0 },                   // +
    { 0, 0, 0, 0, 0x0C, 0x04, 0x08 },                         // ,
    { 0, 0, 0, 0x1F, 0, 0, 0 },                               // -
    { 0, 0, 0, 0, 0, 0x0C, 0x0C },                            // .
    { 0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10 },             // /
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E },             // 0
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },             // 1
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F },             // 2
    { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E },             // 3
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 },             // 4
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E },             // 5
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E },             // 6
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },             // 7
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E },             // 8
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C },             // 9
    { 0, 0x0C, 0x0C, 0, 0x0C, 0x0C, 0 },                      // :
    { 0, 0x0C, 0x0C, 0, 0x0C, 0x04, 0x08 },                   // ;
    { 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02 },             // <
    { 0, 0, 0x1F, 0, 0x1F, 0, 0 },                            // =
    { 0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08 },             // >
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 },             // ?
    { 0x0E, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0E },             // @
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },             // A
    { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E },             // B
    { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E },             // C
    { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C },             // D
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F },             // E
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 },             // F
    { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F },             // G
    { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },             // H
    { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E },             // I
    { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C },             // J
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 },             // K
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F },             // L
    { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 },             // M
    { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 },             // N
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },             // O
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 },             // P
    { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D },             // Q
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 },             // R
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E },             // S
    { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 },             // T
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },             // U
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 },             // V
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A },             // W
    { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 },             // X
    { 0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04 },             // Y
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F },             // Z
};

#define CZ_Z_TEXT   0.10f
#define CZ_Z_SHADOW 0.20f
#define CZ_Z_PANEL  0.30f

static void cz_rect(cz_hud* h, float x, float y, float w, float ht, uint32_t color, float z) {
    kos_g3d_vertex_t* q = cz_quad(&h->m);
    if (!q) return;
    const float x0 = x * h->sx - 1.0f, x1 = (x + w) * h->sx - 1.0f;
    const float y0 = 1.0f - (y + ht) * h->sy, y1 = 1.0f - y * h->sy;
    cz_set(&q[0], x0, y0, z, 0, 0, color);
    cz_set(&q[1], x1, y0, z, 0, 0, color);
    cz_set(&q[2], x1, y1, z, 0, 0, color);
    cz_set(&q[3], x0, y1, z, 0, 0, color);
}

int cz_text_width(const char* s, int scale) {
    int n = 0;
    while (s[n]) ++n;
    return n ? (n * 6 - 1) * scale : 0;
}

// Each glyph as a few rectangles (x, y, w, h in font pixels), made once:
// rows of pixels merged sideways, then downwards while the rows below are
// the same. A letter is 3 to 8 rectangles instead of a quad per pixel run
#define CZ_GLYPH_RECTS 14
static uint8_t g_glyph_rects[59][CZ_GLYPH_RECTS][4];
static uint8_t g_glyph_count[59];
static int g_glyphs_ready;

static void cz_glyphs_init(void) {
    for (int ch = 0; ch < 59; ++ch) {
        uint8_t used[7] = { 0 };
        int n = 0;
        for (int r = 0; r < 7; ++r)
            for (int c = 0; c < 5; ++c) {
                const uint8_t bit = (uint8_t)(0x10 >> c);
                if (!(k_font[ch][r] & bit) || (used[r] & bit)) continue;
                int c1 = c;
                uint8_t mask = 0;
                while (c1 < 5 && (k_font[ch][r] & (0x10 >> c1)) && !(used[r] & (0x10 >> c1))) mask |= (uint8_t)(0x10 >> c1++);
                int r1 = r + 1;
                while (r1 < 7 && (k_font[ch][r1] & mask) == mask && !(used[r1] & mask)) ++r1;
                for (int k = r; k < r1; ++k) used[k] |= mask;
                if (n < CZ_GLYPH_RECTS) {
                    g_glyph_rects[ch][n][0] = (uint8_t)c;
                    g_glyph_rects[ch][n][1] = (uint8_t)r;
                    g_glyph_rects[ch][n][2] = (uint8_t)(c1 - c);
                    g_glyph_rects[ch][n][3] = (uint8_t)(r1 - r);
                    ++n;
                }
            }
        g_glyph_count[ch] = (uint8_t)n;
    }
    g_glyphs_ready = 1;
}

static void cz_glyphs(cz_hud* h, float x, float y, int scale, uint32_t color, const char* s, float z) {
    if (!g_glyphs_ready) cz_glyphs_init();
    const float k = (float)scale;
    for (; *s; ++s, x += 6.0f * k) {
        int ch = (unsigned char)*s;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch < 32 || ch > 'Z') ch = '?';
        ch -= 32;
        for (int i = 0; i < g_glyph_count[ch]; ++i) {
            const uint8_t* r = g_glyph_rects[ch][i];
            cz_rect(h, x + r[0] * k, y + r[1] * k, r[2] * k, r[3] * k, color, z);
        }
    }
}

// align: 0 left, 1 centre, 2 right of x
static void cz_text(cz_hud* h, float x, float y, int scale, uint32_t color, const char* s, int align) {
    const int w = cz_text_width(s, scale);
    if (align == 1) x -= (float)(w / 2);
    else if (align == 2) x -= (float)w;
    cz_glyphs(h, x, y, scale, color, s, CZ_Z_TEXT);
    cz_glyphs(h, x + (float)scale, y + (float)scale, scale, 0x000000, s, CZ_Z_SHADOW);
}

static char* cz_utoa(char* out, uint32_t v) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *out++ = tmp[--n];
    *out = 0;
    return out;
}

static char* cz_cat(char* out, const char* s) {
    while (*s) *out++ = *s++;
    *out = 0;
    return out;
}

static char* cz_time(char* out, float seconds) {
    const uint32_t t = (uint32_t)seconds;
    out = cz_utoa(out, t / 60);
    *out++ = ':';
    if (t % 60 < 10) *out++ = '0';
    return cz_utoa(out, t % 60);
}

static void cz_frame_border(cz_hud* h, float w, float ht, float left, float right, float top, uint32_t color) {
    cz_rect(h, 0, 0, w, top, color, CZ_Z_PANEL);
    cz_rect(h, 0, ht - top, w, top, color, CZ_Z_PANEL);
    cz_rect(h, 0, top, left, ht - 2 * top, color, CZ_Z_PANEL);
    cz_rect(h, w - right, top, right, ht - 2 * top, color, CZ_Z_PANEL);
}

void cz_build_hud(const cz_game* g, const cz_view* v, cz_hud* h) {
    const float w = (float)v->width, ht = (float)v->height;
    const int s = v->height >= 480 ? 2 : 1;
    char buf[64];
    char* p;

    if (v->screen == CZ_SCREEN_TITLE) {
        cz_text(h, w / 2, ht * 0.12f, 6 * s, 0xE07020, "CENIZA", 1);
        cz_text(h, w / 2, ht * 0.12f + 48.0f * (float)s, s, 0xC0B0A0, "UN DESCENSO A LA FUNDICION", 1);
        if (((int)(v->time * 2.0f)) & 1) cz_text(h, w / 2, ht * 0.45f, 2 * s, 0xFFE070, "ENTER: JUGAR", 1);
        cz_text(h, w / 2, ht * 0.45f + 20.0f * (float)s, 2 * s, 0xD0C8C0, "ESC: SALIR", 1);
        const float y = ht * 0.68f;
        cz_text(h, w / 2, y, s, 0xB0A8A0, "WASD O FLECHAS: MOVER   MAYUS: CORRER", 1);
        cz_text(h, w / 2, y + 10.0f * (float)s, s, 0xB0A8A0, "CTRL, ESPACIO O CLIC: DISPARAR", 1);
        cz_text(h, w / 2, y + 20.0f * (float)s, s, 0xB0A8A0, "CLIC DERECHO Y ARRASTRAR: MIRAR", 1);
        cz_text(h, w / 2, y + 30.0f * (float)s, s, 0xB0A8A0, "1, 2, Q: ARMA   M: MUSICA", 1);
        p = cz_cat(buf, "3D: ");
        p = cz_cat(p, v->renderer ? v->renderer : "?");
        p = cz_cat(p, v->music ? "   MUSICA: SI" : "   MUSICA: NO");
        cz_text(h, w / 2, ht - 12.0f * (float)s, s, 0x807870, buf, 1);
        return;
    }

    // Flashes around the edges: red when hurt (thicker on the side it came
    // from), yellow when something was picked up
    if (g->damage_t > 0.0f) {
        const float t = g->damage_t * ht * 0.06f;
        cz_frame_border(h, w, ht, t * (1.0f + cz_maxf(0.0f, -g->hurt_dir) * 1.5f),
                        t * (1.0f + cz_maxf(0.0f, g->hurt_dir) * 1.5f), t, 0xA00000);
    } else if (g->pickup_t > 0.0f) {
        const float t = g->pickup_t * ht * 0.02f;
        cz_frame_border(h, w, ht, t, t, t, 0xD0C040);
    }

    if (v->screen == CZ_SCREEN_DEAD) {
        cz_frame_border(h, w, ht, w * 0.04f, w * 0.04f, ht * 0.04f, 0x600000);
        cz_text(h, w / 2, ht * 0.3f, 4 * s, 0xE02020, "HAS CAIDO", 1);
        if (g->state_t > 1.0f) cz_text(h, w / 2, ht * 0.3f + 40.0f * (float)s, s, 0xE0D0D0, "ENTER: REINTENTAR    ESC: MENU", 1);
    } else if (v->screen == CZ_SCREEN_WON) {
        cz_text(h, w / 2, ht * 0.2f, 3 * s, 0x60FFD0, "NIVEL SUPERADO", 1);
        float y = ht * 0.2f + 36.0f * (float)s;
        p = cz_cat(buf, "TIEMPO  ");
        cz_time(p, g->time);
        cz_text(h, w / 2, y, 2 * s, 0xF0E8E0, buf, 1);
        p = cz_cat(buf, "ENEMIGOS  ");
        p = cz_utoa(p, (uint32_t)g->kills);
        p = cz_cat(p, "/");
        cz_utoa(p, (uint32_t)g->total_enemies);
        cz_text(h, w / 2, y + 18.0f * (float)s, 2 * s, 0xF0E8E0, buf, 1);
        p = cz_cat(buf, "OBJETOS  ");
        p = cz_utoa(p, (uint32_t)g->items_taken);
        p = cz_cat(p, "/");
        cz_utoa(p, (uint32_t)g->total_items);
        cz_text(h, w / 2, y + 36.0f * (float)s, 2 * s, 0xF0E8E0, buf, 1);
        if (g->state_t > 1.0f) cz_text(h, w / 2, y + 62.0f * (float)s, s, 0xE0D0D0, "ENTER: JUGAR DE NUEVO    ESC: MENU", 1);
    } else {
        // Crosshair
        const float cx = w / 2, cy = ht / 2, a = (float)(2 * s), l = (float)(3 * s), t = (float)s;
        cz_rect(h, cx - a - l, cy, l, t, 0xE0E0D0, CZ_Z_TEXT);
        cz_rect(h, cx + a + t, cy, l, t, 0xE0E0D0, CZ_Z_TEXT);
        cz_rect(h, cx, cy - a - l, t, l, 0xE0E0D0, CZ_Z_TEXT);
        cz_rect(h, cx, cy + a + t, t, l, 0xE0E0D0, CZ_Z_TEXT);
    }

    // Health, ammunition, monsters left, time
    const float bottom = ht - 25.0f * (float)s;
    cz_text(h, 6.0f * (float)s, bottom - 10.0f * (float)s, s, 0xC0B8B0, "SALUD", 0);
    cz_utoa(buf, (uint32_t)g->health);
    const uint32_t hc = g->health > 60 ? 0x70E070 : g->health > 30 ? 0xF0D040 : 0xF04030;
    cz_text(h, 6.0f * (float)s, bottom, 3 * s, hc, buf, 0);

    const int ammo = g->weapon == CZ_WEAPON_PISTOL ? g->bullets : g->shells;
    cz_text(h, w - 6.0f * (float)s, bottom - 10.0f * (float)s, s, 0xC0B8B0,
            g->weapon == CZ_WEAPON_PISTOL ? "PISTOLA - BALAS" : "ESCOPETA - CARTUCHOS", 2);
    cz_utoa(buf, (uint32_t)ammo);
    cz_text(h, w - 6.0f * (float)s, bottom, 3 * s, ammo > 0 ? 0xF0D890 : 0xF04030, buf, 2);

    p = cz_cat(buf, "ENEMIGOS ");
    p = cz_utoa(p, (uint32_t)g->kills);
    p = cz_cat(p, "/");
    cz_utoa(p, (uint32_t)g->total_enemies);
    cz_text(h, 6.0f * (float)s, 6.0f * (float)s, s, 0xD0C8C0, buf, 0);
    cz_time(buf, g->time);
    cz_text(h, w - 6.0f * (float)s, 6.0f * (float)s, s, 0xD0C8C0, buf, 2);
    if (v->fps > 0) {
        p = cz_utoa(buf, (uint32_t)v->fps);
        cz_cat(p, " FPS");
        cz_text(h, w - 6.0f * (float)s, 16.0f * (float)s, s, 0x908880, buf, 2);
    }
    if (g->msg_t > 0.0f && g->state == CZ_STATE_PLAYING)
        cz_text(h, w / 2, ht * 0.26f, 2 * s, 0xFFE070, g->msg, 1);
}
