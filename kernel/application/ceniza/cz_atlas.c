// Ceniza: the texture atlas, painted by code (see cz_atlas.h)
#include "cz_atlas.h"

static uint32_t cz_hash(uint32_t x, uint32_t y, uint32_t seed) {
    uint32_t h = x * 374761393u + y * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

// 0..255, changing smoothly over cells of `cell` texels; wraps every 64
static int cz_vnoise(int x, int y, int cell, uint32_t seed) {
    const int n = CZ_TILE / cell;
    const int cx = x / cell, cy = y / cell;
    const int fx = (x % cell) * 256 / cell, fy = (y % cell) * 256 / cell;
    const int a = (int)(cz_hash((uint32_t)(cx % n), (uint32_t)(cy % n), seed) & 255);
    const int b = (int)(cz_hash((uint32_t)((cx + 1) % n), (uint32_t)(cy % n), seed) & 255);
    const int c = (int)(cz_hash((uint32_t)(cx % n), (uint32_t)((cy + 1) % n), seed) & 255);
    const int d = (int)(cz_hash((uint32_t)((cx + 1) % n), (uint32_t)((cy + 1) % n), seed) & 255);
    const int top = a + (b - a) * fx / 256, bottom = c + (d - c) * fx / 256;
    return top + (bottom - top) * fy / 256;
}

static uint32_t cz_color3(int r, int g, int b) {
    r = cz_clampi(r, 0, 255);
    g = cz_clampi(g, 0, 255);
    b = cz_clampi(b, 0, 255);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

static uint32_t cz_scale(uint32_t c, int k) {   // k: 256 = unchanged
    return cz_color3((int)((c >> 16) & 255) * k / 256, (int)((c >> 8) & 255) * k / 256, (int)(c & 255) * k / 256);
}

static uint32_t cz_brick(int x, int y) {
    const int row = y / 16, by = y % 16;
    const int bx = (x + (row & 1) * 16) % 64;
    const int brick = (x + (row & 1) * 16) / 32;
    const int grain = (int)(cz_hash((uint32_t)x, (uint32_t)y, 11) % 25) - 12;
    if (by < 2 || bx % 32 < 2) {
        const int m = 58 + grain / 2;
        return cz_color3(m, m - 6, m - 10);
    }
    const uint32_t h = cz_hash((uint32_t)brick, (uint32_t)row, 7);
    int r = 118 + (int)(h % 34), g = 48 + (int)((h >> 8) % 18), b = 38 + (int)((h >> 16) % 14);
    const int soot = cz_vnoise(x, y, 16, 3) / 6 - 20;
    int k = 256;
    if (by == 2) k = 300;                 // lit top edge
    else if (by == 15) k = 190;           // shadowed bottom edge
    if (bx % 32 == 2) k = k * 280 / 256;
    if (bx % 32 == 31) k = k * 200 / 256;
    return cz_scale(cz_color3(r + grain - soot, g + grain - soot, b + grain - soot), k);
}

static uint32_t cz_metal(int x, int y) {
    const int px = x % 32, py = y % 32;
    const int streak = cz_vnoise(x, y * 4 % 64, 8, 21) / 8 - 16;
    const int grain = (int)(cz_hash((uint32_t)x, (uint32_t)y, 23) % 13) - 6;
    int r = 78 + streak + grain, g = 84 + streak + grain, b = 98 + streak + grain;
    const int rust = cz_vnoise(x, y, 16, 29);
    if (rust > 170) {
        const int k = (rust - 170) * 2;
        r += k / 2;
        g -= k / 6;
        b -= k / 3;
    }
    uint32_t c = cz_color3(r, g, b);
    if (px < 2 || py < 2) return cz_scale(c, 110);                       // seams
    if (px == 2 || py == 2) return cz_scale(c, 320);                     // lit panel edge
    const int rx = px < 16 ? px - 6 : px - 26, ry = py < 16 ? py - 6 : py - 26;
    if (rx >= -1 && rx <= 1 && ry >= -1 && ry <= 1) return cz_scale(c, rx + ry < 0 ? 360 : 300);   // rivets
    if (rx >= -1 && rx <= 2 && ry >= -1 && ry <= 2) return cz_scale(c, 150);                     // their shadow
    return c;
}

static uint32_t cz_moss(int x, int y) {
    const int row = y / 16;
    const int off = (int)(cz_hash((uint32_t)row, 0, 41) % 21);
    const int sx = (x + off) % 64;
    const int stone = sx / 21;
    const int ex = sx % 21, ey = y % 16;
    const int grain = (int)(cz_hash((uint32_t)x, (uint32_t)y, 43) % 21) - 10;
    if (ey < 2 || ex < 2) return cz_color3(36 + grain / 2, 38 + grain / 2, 34);
    const uint32_t h = cz_hash((uint32_t)stone, (uint32_t)row, 47);
    const int base = 84 + (int)(h % 28) + cz_vnoise(x, y, 8, 53) / 10 - 12 + grain;
    int r = base, g = base + 2, b = base - 4;
    const int moss = cz_vnoise(x, y, 16, 59) + y * 2 - 64;
    if (moss > 140) {
        const int k = cz_clampi((moss - 140) * 3, 0, 256);
        r = (r * (256 - k) + 44 * k) / 256;
        g = (g * (256 - k) + (96 + grain) * k) / 256;
        b = (b * (256 - k) + 38 * k) / 256;
    }
    int k = 256;
    if (ey == 2 || ex == 2) k = 290;
    if (ey == 15 || ex == 20) k = 200;
    return cz_scale(cz_color3(r, g, b), k);
}

static uint32_t cz_floor_tex(int x, int y) {
    const int px = x % 32, py = y % 32;
    const int grain = (int)(cz_hash((uint32_t)x, (uint32_t)y, 61) % 17) - 8;
    const uint32_t h = cz_hash((uint32_t)(x / 32), (uint32_t)(y / 32), 67);
    const int base = 56 + (int)(h % 14) + cz_vnoise(x, y, 16, 71) / 12 - 10 + grain;
    if (px == 0 || py == 0) return cz_color3(24, 22, 20);
    if (px == 1 || py == 1) return cz_scale(cz_color3(base, base - 3, base - 6), 300);
    // A crack: a crooked diagonal in some tiles
    if ((h >> 8) % 3 == 0) {
        const int crack = py + (cz_vnoise(x, y, 8, 73) / 64) - 1;
        if (cz_absf((float)(px - crack)) < 1.0f && px > 4 && px < 28) return cz_color3(20, 18, 16);
    }
    return cz_color3(base, base - 3, base - 6);
}

static uint32_t cz_ceiling(int x, int y) {
    const int board = y / 8, by = y % 8;
    const int grain = cz_vnoise(x * 4 % 64, y, 4, 79 + (uint32_t)board) / 10;
    const uint32_t h = cz_hash((uint32_t)board, 0, 83);
    const int base = 40 + (int)(h % 12) + grain - 12;
    if (by == 0) return cz_color3(12, 10, 9);
    if (by == 7) return cz_color3(base * 3 / 4, base * 3 / 5, base / 2);
    if ((x + (int)(h % 64)) % 64 == 0) return cz_color3(14, 12, 10);   // the end of a board
    return cz_color3(base, base * 5 / 6, base * 2 / 3);
}

static uint32_t cz_exit(int x, int y) {
    const int cx = x - 32, cy = y - 32;
    const int ring = (int)cz_sqrtf((float)(cx * cx + cy * cy));
    const int grain = (int)(cz_hash((uint32_t)x, (uint32_t)y, 89) % 15);
    int r = 14 + grain, g = 50 + grain, b = 46 + grain;
    if (ring % 10 < 2 && ring < 30) { r = 90; g = 255; b = 210; }
    else if (ring % 10 == 2 && ring < 30) { r = 40; g = 160; b = 130; }
    if (x % 32 == 0 || y % 32 == 0) { r = 30; g = 110; b = 90; }
    return cz_color3(r, g, b);
}

void cz_atlas_tile(int kind, int* tx, int* ty) {
    // The floor's block takes tiles 0..2 x 0..2; the others, the rest of row 0
    static const uint8_t k_at[CZ_TEX_COUNT][2] = { { 3, 0 }, { 4, 0 }, { 5, 0 }, { 1, 1 }, { 6, 0 }, { 7, 0 } };
    *tx = k_at[kind][0];
    *ty = k_at[kind][1];
}

void cz_atlas_build(uint32_t* pixels) {
    for (uint32_t i = 0; i < (uint32_t)CZ_ATLAS_SIZE * CZ_ATLAS_SIZE; ++i) pixels[i] = 0xFF00FF;
    for (int kind = 0; kind < CZ_TEX_COUNT; ++kind) {
        int tx, ty;
        cz_atlas_tile(kind, &tx, &ty);
        const int copies = kind == CZ_TEX_FLOOR ? 1 : 0;      // the floor: a block around its tile
        for (int y = 0; y < CZ_TILE; ++y)
            for (int x = 0; x < CZ_TILE; ++x) {
                uint32_t c;
                switch (kind) {
                    case CZ_TEX_BRICK: c = cz_brick(x, y); break;
                    case CZ_TEX_METAL: c = cz_metal(x, y); break;
                    case CZ_TEX_MOSS: c = cz_moss(x, y); break;
                    case CZ_TEX_FLOOR: c = cz_floor_tex(x, y); break;
                    case CZ_TEX_CEILING: c = cz_ceiling(x, y); break;
                    default: c = cz_exit(x, y); break;
                }
                for (int by = -copies; by <= copies; ++by)
                    for (int bx = -copies; bx <= copies; ++bx)
                        pixels[((ty + by) * CZ_TILE + y) * CZ_ATLAS_SIZE + (tx + bx) * CZ_TILE + x] = c;
            }
    }
}

void cz_atlas_uv(int kind, int32_t* u0, int32_t* v0, int32_t* u1, int32_t* v1) {
    int tx, ty;
    cz_atlas_tile(kind, &tx, &ty);
    // (texel + 0.5) / 512 in 16.16 is (2 * texel + 1) * 64
    *u0 = (tx * 2 * CZ_TILE + 1) * 64;
    *u1 = ((tx + 1) * 2 * CZ_TILE - 1) * 64;
    *v0 = (ty * 2 * CZ_TILE + 1) * 64;
    *v1 = ((ty + 1) * 2 * CZ_TILE - 1) * 64;
}

void cz_atlas_floor_uv(float fx, float fz, int32_t* u, int32_t* v) {
    int tx, ty;
    cz_atlas_tile(CZ_TEX_FLOOR, &tx, &ty);
    // A cell is CZ_TILE texels: (tile + f) * 64 / 512 of the atlas
    const float one = 65536.0f * (float)CZ_TILE / (float)CZ_ATLAS_SIZE;
    *u = (int32_t)(((float)tx + cz_clampf(fx, -1.0f, 2.0f)) * one);
    *v = (int32_t)(((float)ty + cz_clampf(fz, -1.0f, 2.0f)) * one);
}
