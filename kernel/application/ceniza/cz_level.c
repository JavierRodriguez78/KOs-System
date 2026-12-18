// Ceniza: the level grid (see cz_level.h)
#include "cz_level.h"

static void cz_zero(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    while (n--) *b++ = 0;
}

static int cz_add_spawn(cz_level* lv, int type, int x, int z) {
    if (lv->nspawns >= CZ_MAX_SPAWNS) return -1;
    lv->spawns[lv->nspawns].type = (uint8_t)type;
    lv->spawns[lv->nspawns].x = (uint8_t)x;
    lv->spawns[lv->nspawns].z = (uint8_t)z;
    ++lv->nspawns;
    return 0;
}

// Light from the lamps: 3 in the lamp's cell, one less every 1.6 cells, and
// the exit glows a little too
static void cz_light(cz_level* lv) {
    for (int i = 0; i < lv->nspawns; ++i) {
        const int lamp = lv->spawns[i].type == CZ_SPAWN_LAMP;
        if (!lamp) continue;
        const float lx = lv->spawns[i].x + 0.5f, lz = lv->spawns[i].z + 0.5f;
        for (int z = 0; z < lv->h; ++z)
            for (int x = 0; x < lv->w; ++x) {
                const float dx = x + 0.5f - lx, dz = z + 0.5f - lz;
                const float d = cz_sqrtf(dx * dx + dz * dz);
                const int l = CZ_LIGHT_MAX - (int)(d / 1.6f);
                if (l > lv->light[z][x]) lv->light[z][x] = (uint8_t)l;
            }
    }
    for (int z = 0; z < lv->h; ++z)
        for (int x = 0; x < lv->w; ++x)
            if (lv->floor[z][x] == CZ_FLOOR_EXIT && lv->light[z][x] < 2) lv->light[z][x] = 2;
}

int cz_level_parse(cz_level* lv, const char* text, const char** why, int* line) {
    const char* dummy_why;
    int dummy_line;
    if (!why) why = &dummy_why;
    if (!line) line = &dummy_line;
    *why = "";
    *line = 0;
    cz_zero(lv, sizeof *lv);
    if (!text) { *why = "no text"; return -1; }

    int starts = 0, src_line = 0;
    const char* p = text;
    while (*p) {
        const char* end = p;
        while (*end && *end != '\n') ++end;
        ++src_line;
        int len = (int)(end - p);
        for (int i = 0; i < len; ++i)
            if (p[i] == ';') { len = i; break; }
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\r' || p[len - 1] == '\t')) --len;
        if (len > 0) {
            if (lv->h >= CZ_MAP_MAX) { *why = "more than 64 rows"; *line = src_line; return -1; }
            if (len > CZ_MAP_MAX) { *why = "a row longer than 64 cells"; *line = src_line; return -1; }
            const int z = lv->h++;
            if (len > lv->w) lv->w = len;
            for (int x = 0; x < CZ_MAP_MAX; ++x) lv->cell[z][x] = CZ_CELL_BRICK;
            for (int x = 0; x < len; ++x) {
                uint8_t c = CZ_CELL_EMPTY;
                int spawn = -1;
                switch (p[x]) {
                    case '#': case ' ': c = CZ_CELL_BRICK; break;
                    case '=': c = CZ_CELL_METAL; break;
                    case '%': c = CZ_CELL_MOSS; break;
                    case '.': break;
                    case 'X': lv->floor[z][x] = CZ_FLOOR_EXIT; break;
                    case '>': case '<': case '^': case 'v':
                        ++starts;
                        lv->start_x = x + 0.5f;
                        lv->start_z = z + 0.5f;
                        lv->start_yaw = p[x] == '>' ? 0.0f : p[x] == '<' ? CZ_PI : p[x] == 'v' ? CZ_HALF_PI : -CZ_HALF_PI;
                        break;
                    case 'r': spawn = CZ_SPAWN_RONDADOR; break;
                    case 'c': spawn = CZ_SPAWN_CENTINELA; break;
                    case 'h': spawn = CZ_SPAWN_HEALTH; break;
                    case 'b': spawn = CZ_SPAWN_BULLETS; break;
                    case 's': spawn = CZ_SPAWN_SHELLS; break;
                    case 'S': spawn = CZ_SPAWN_SHOTGUN; break;
                    case '*': spawn = CZ_SPAWN_LAMP; break;
                    default: *why = "unknown character"; *line = src_line; return -1;
                }
                lv->cell[z][x] = c;
                if (spawn >= 0 && cz_add_spawn(lv, spawn, x, z) != 0) {
                    *why = "too many monsters, items and lamps";
                    *line = src_line;
                    return -1;
                }
            }
        }
        p = *end ? end + 1 : end;
    }
    if (lv->h == 0) { *why = "empty map"; return -1; }
    if (starts != 1) { *why = starts ? "more than one player start" : "no player start (> < ^ v)"; return -1; }
    cz_light(lv);
    return 0;
}

int cz_level_solid(const cz_level* lv, int x, int z) {
    if (x < 0 || z < 0 || x >= lv->w || z >= lv->h) return 1;
    return lv->cell[z][x] != CZ_CELL_EMPTY;
}

static int cz_box_hits(const cz_level* lv, float x, float z, float r) {
    const int x0 = cz_floori(x - r), x1 = cz_floori(x + r);
    const int z0 = cz_floori(z - r), z1 = cz_floori(z + r);
    for (int cz = z0; cz <= z1; ++cz)
        for (int cx = x0; cx <= x1; ++cx)
            if (cz_level_solid(lv, cx, cz)) return 1;
    return 0;
}

void cz_level_move(const cz_level* lv, float* x, float* z, float dx, float dz, float r) {
    const float eps = 0.001f;
    const float big = cz_maxf(cz_absf(dx), cz_absf(dz));
    int steps = (int)(big / 0.2f) + 1;
    if (steps > 64) steps = 64;
    const float sx = dx / (float)steps, sz = dz / (float)steps;
    for (int i = 0; i < steps; ++i) {
        if (sx != 0.0f) {
            float nx = *x + sx;
            if (cz_box_hits(lv, nx, *z, r)) {
                if (sx > 0.0f) nx = (float)cz_floori(nx + r) - r - eps;
                else nx = (float)(cz_floori(nx - r) + 1) + r + eps;
                if (cz_box_hits(lv, nx, *z, r)) nx = *x;
            }
            *x = nx;
        }
        if (sz != 0.0f) {
            float nz = *z + sz;
            if (cz_box_hits(lv, *x, nz, r)) {
                if (sz > 0.0f) nz = (float)cz_floori(nz + r) - r - eps;
                else nz = (float)(cz_floori(nz - r) + 1) + r + eps;
                if (cz_box_hits(lv, *x, nz, r)) nz = *z;
            }
            *z = nz;
        }
    }
}

// Walks the cells a ray crosses (a DDA). mark, when not NULL, gets every
// empty cell. Returns the distance to the first solid cell, or maxd
static float cz_walk(const cz_level* lv, float x, float z, float dx, float dz, float maxd,
                     int* hx, int* hz, uint8_t (*mark)[CZ_MAP_MAX]) {
    int mx = cz_floori(x), mz = cz_floori(z);
    if (cz_level_solid(lv, mx, mz)) {
        if (hx) *hx = mx;
        if (hz) *hz = mz;
        return 0.0f;
    }
    const float ddx = dx == 0.0f ? 1e30f : cz_absf(1.0f / dx);
    const float ddz = dz == 0.0f ? 1e30f : cz_absf(1.0f / dz);
    const int stepx = dx < 0.0f ? -1 : 1, stepz = dz < 0.0f ? -1 : 1;
    float sx = dx < 0.0f ? (x - (float)mx) * ddx : ((float)mx + 1.0f - x) * ddx;
    float sz = dz < 0.0f ? (z - (float)mz) * ddz : ((float)mz + 1.0f - z) * ddz;
    if (mark) mark[mz][mx] = 1;
    for (int guard = 0; guard < 4 * CZ_MAP_MAX; ++guard) {
        float t;
        if (sx < sz) { t = sx; sx += ddx; mx += stepx; }
        else { t = sz; sz += ddz; mz += stepz; }
        if (t > maxd) return maxd;
        if (cz_level_solid(lv, mx, mz)) {
            if (hx) *hx = mx;
            if (hz) *hz = mz;
            return t;
        }
        if (mark) mark[mz][mx] = 1;
    }
    return maxd;
}

float cz_level_ray(const cz_level* lv, float x, float z, float dx, float dz, float maxd, int* cx, int* cz) {
    return cz_walk(lv, x, z, dx, dz, maxd, cx, cz, 0);
}

int cz_level_los(const cz_level* lv, float x0, float z0, float x1, float z1) {
    const float dx = x1 - x0, dz = z1 - z0;
    const float d = cz_sqrtf(dx * dx + dz * dz);
    if (d < 1e-4f) return !cz_level_solid(lv, cz_floori(x0), cz_floori(z0));
    return cz_walk(lv, x0, z0, dx / d, dz / d, d, 0, 0, 0) >= d;
}

int cz_level_visible(const cz_level* lv, float x, float z, float yaw, float half_fov, float maxd,
                     uint8_t vis[CZ_MAP_MAX][CZ_MAP_MAX]) {
    static uint8_t seen[CZ_MAP_MAX][CZ_MAP_MAX];
    cz_zero(seen, sizeof seen);
    cz_zero(vis, CZ_MAP_MAX * CZ_MAP_MAX);
    // About one ray every 0.45 degrees: at 24 cells they are 0.19 cells apart
    int rays = (int)(2.0f * half_fov / 0.008f) + 2;
    if (rays > 1024) rays = 1024;
    for (int i = 0; i < rays; ++i) {
        const float a = yaw - half_fov + 2.0f * half_fov * (float)i / (float)(rays - 1);
        cz_walk(lv, x, z, cz_cosf(a), cz_sinf(a), maxd, 0, 0, seen);
    }
    // The cells around the camera, whatever the rays did
    const int px = cz_floori(x), pz = cz_floori(z);
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx) {
            const int cx = px + dx, cz = pz + dz;
            if (cx >= 0 && cz >= 0 && cx < lv->w && cz < lv->h && !cz_level_solid(lv, cx, cz)) seen[cz][cx] = 1;
        }
    int n = 0;
    for (int cz = 0; cz < lv->h; ++cz)
        for (int cx = 0; cx < lv->w; ++cx) {
            if (cz_level_solid(lv, cx, cz)) continue;
            int on = seen[cz][cx];
            if (!on) {
                on = (cx > 0 && seen[cz][cx - 1]) || (cx + 1 < CZ_MAP_MAX && seen[cz][cx + 1]) ||
                     (cz > 0 && seen[cz - 1][cx]) || (cz + 1 < CZ_MAP_MAX && seen[cz + 1][cx]);
            }
            if (on) { vis[cz][cx] = 1; ++n; }
        }
    return n;
}
