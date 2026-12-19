// Host tests of the game ceniza (cmake --build <build> --target ceniza_tests):
// the level, the rules, the renderer (drawn by libgfx3d on the CPU) and the
// mixer, with ASan and UBSan. CZ_TEST_PPM=<dir> also writes the frames drawn.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/level.h"
#include "game/game.h"
#include "gfx/atlas.h"
#include "gfx/render.h"
#include "audio/audio.h"
#include "game/maps.h"

static int g_checks, g_failures;

#define CHECK(cond) do { \
    ++g_checks; \
    if (!(cond)) { ++g_failures; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static const cz_input k_idle;

// ---- Maths ----------------------------------------------------------------------

static void test_math(void) {
    // Rounding to the nearest integer without a cast, as lrintf does
    int wrong = 0;
    for (int i = -300000; i <= 300000; ++i) {
        const float v = (float)i * 0.37f;
        wrong += cz_round(v) != (int32_t)lrintf(v);
    }
    CHECK(wrong == 0);
    CHECK(cz_round(2.5f) == 2 && cz_round(3.5f) == 4 && cz_round(-1.6f) == -2 && cz_round(-0.4f) == 0);
    CHECK(cz_round(2000000000.0f) == 2000000000 && cz_round(-2000000000.0f) == -2000000000);
    float worst = 0.0f;
    for (int i = -4000; i <= 4000; ++i) {
        const float a = (float)i * 0.01f;
        worst = fmaxf(worst, fabsf(cz_sinf(a) - sinf(a)));
        worst = fmaxf(worst, fabsf(cz_cosf(a) - cosf(a)));
    }
    CHECK(worst < 1e-4f);
    float worst_atan = 0.0f;
    for (int i = 0; i < 360; ++i) {
        const float a = (float)i * 0.0174533f - 3.1f;
        const float x = cosf(a) * 3.0f, y = sinf(a) * 3.0f;
        worst_atan = fmaxf(worst_atan, fabsf(cz_wrap_angle(cz_atan2f(y, x) - atan2f(y, x))));
    }
    CHECK(worst_atan < 0.01f);
    CHECK(fabsf(cz_sqrtf(2.0f) - 1.41421356f) < 1e-5f);
    CHECK(cz_floori(-0.5f) == -1 && cz_floori(2.0f) == 2 && cz_floori(2.9f) == 2);
}

// ---- The level ------------------------------------------------------------------

static const char k_room[] =
    "#######\n"
    "#>....#\n"
    "#..r..#   ; a comment\n"
    "#.....#\n"
    "###.###\n"
    "#..X..#\n"
    "#######\n";

static void test_level(void) {
    static cz_level lv;
    const char* why;
    int line;
    CHECK(cz_level_parse(&lv, k_room, &why, &line) == 0);
    CHECK(lv.w == 7 && lv.h == 7);
    CHECK(lv.start_x == 1.5f && lv.start_z == 1.5f && lv.start_yaw == 0.0f);
    CHECK(lv.nspawns == 1 && lv.spawns[0].type == CZ_SPAWN_RONDADOR && lv.spawns[0].x == 3 && lv.spawns[0].z == 2);
    CHECK(lv.floor[5][3] == CZ_FLOOR_EXIT && lv.light[5][3] >= 2);
    CHECK(cz_level_solid(&lv, 0, 0) && !cz_level_solid(&lv, 1, 1) && cz_level_solid(&lv, -1, 3) && cz_level_solid(&lv, 3, 99));

    CHECK(cz_level_parse(&lv, "###\n#.#\n###\n", &why, &line) != 0 && strstr(why, "no player start"));
    CHECK(cz_level_parse(&lv, "#>>#\n", &why, &line) != 0 && strstr(why, "more than one"));
    CHECK(cz_level_parse(&lv, "#>#\n#!#\n", &why, &line) != 0 && line == 2);
    char wide[80];
    memset(wide, '.', 70);
    wide[0] = '>';
    wide[70] = 0;
    CHECK(cz_level_parse(&lv, wide, &why, &line) != 0 && strstr(why, "64"));

    // Rays and sight
    CHECK(cz_level_parse(&lv, k_room, &why, &line) == 0);
    int cx = -1, cz = -1;
    const float d = cz_level_ray(&lv, 1.5f, 1.5f, 1.0f, 0.0f, 50.0f, &cx, &cz);
    CHECK(fabsf(d - 4.5f) < 1e-4f && cx == 6 && cz == 1);
    CHECK(fabsf(cz_level_ray(&lv, 1.5f, 1.5f, 0.0f, 1.0f, 2.0f, 0, 0) - 2.0f) < 1e-4f);   // nothing within 2
    CHECK(cz_level_los(&lv, 1.5f, 1.5f, 5.5f, 3.5f));
    CHECK(!cz_level_los(&lv, 1.5f, 1.5f, 1.5f, 5.5f));          // the wall in row 4
    CHECK(cz_level_los(&lv, 3.5f, 1.5f, 3.5f, 5.5f));           // through the door

    // Walking: never into a wall, sliding along it
    float x = 1.5f, z = 1.5f;
    for (int i = 0; i < 100; ++i) cz_level_move(&lv, &x, &z, 0.2f, 0.0f, CZ_PLAYER_RADIUS);
    CHECK(x < 6.0f - CZ_PLAYER_RADIUS + 1e-3f && x > 5.7f);
    x = 1.5f; z = 1.5f;
    cz_level_move(&lv, &x, &z, -1.0f, 0.5f, CZ_PLAYER_RADIUS);   // into the west wall, sliding south
    CHECK(x >= 1.0f + CZ_PLAYER_RADIUS - 1e-3f && fabsf(z - 2.0f) < 1e-4f);
    x = 4.5f; z = 3.5f;
    for (int i = 0; i < 50; ++i) cz_level_move(&lv, &x, &z, 0.05f, 0.3f, CZ_PLAYER_RADIUS);
    CHECK(z < 4.0f - CZ_PLAYER_RADIUS + 1e-3f && x > 5.7f);    // beside the door: along the wall, not through

    // What can be seen: looking at the door from the room, the far room
    // shows through it; looking away, it does not
    static uint8_t vis[CZ_MAP_MAX][CZ_MAP_MAX];
    CHECK(cz_level_visible(&lv, 3.5f, 1.5f, CZ_HALF_PI, 0.8f, 30.0f, vis) > 0);
    CHECK(vis[5][3] && vis[3][3] && vis[2][3]);
    cz_level_visible(&lv, 3.5f, 1.5f, -CZ_HALF_PI, 0.8f, 30.0f, vis);
    CHECK(!vis[5][3] && !vis[5][1]);
}

// The built-in level: every open cell can be reached from the start
static void test_builtin_level(void) {
    static cz_level lv;
    const char* why = "";
    int line = 0;
    CHECK(cz_level_parse(&lv, cz_map_fundicion, &why, &line) == 0);
    if (*why) printf("  %s (line %d)\n", why, line);
    static uint8_t seen[CZ_MAP_MAX][CZ_MAP_MAX];
    static int queue[CZ_MAP_MAX * CZ_MAP_MAX];
    memset(seen, 0, sizeof seen);
    int head = 0, tail = 0;
    const int sx = (int)lv.start_x, sz = (int)lv.start_z;
    queue[tail++] = sz * CZ_MAP_MAX + sx;
    seen[sz][sx] = 1;
    while (head < tail) {
        const int c = queue[head++], x = c % CZ_MAP_MAX, z = c / CZ_MAP_MAX;
        const int nx[4] = { x + 1, x - 1, x, x }, nz[4] = { z, z, z + 1, z - 1 };
        for (int k = 0; k < 4; ++k)
            if (!cz_level_solid(&lv, nx[k], nz[k]) && !seen[nz[k]][nx[k]]) {
                seen[nz[k]][nx[k]] = 1;
                queue[tail++] = nz[k] * CZ_MAP_MAX + nx[k];
            }
    }
    int open = 0, reached_exit = 0, monsters = 0, shotgun = 0;
    for (int z = 0; z < lv.h; ++z)
        for (int x = 0; x < lv.w; ++x)
            if (!cz_level_solid(&lv, x, z)) {
                ++open;
                if (!seen[z][x]) printf("  unreachable cell %d,%d\n", x, z);
                if (lv.floor[z][x] == CZ_FLOOR_EXIT && seen[z][x]) reached_exit = 1;
            }
    CHECK(tail == open);
    CHECK(reached_exit);
    for (int i = 0; i < lv.nspawns; ++i) {
        monsters += lv.spawns[i].type == CZ_SPAWN_RONDADOR || lv.spawns[i].type == CZ_SPAWN_CENTINELA;
        shotgun += lv.spawns[i].type == CZ_SPAWN_SHOTGUN;
    }
    CHECK(monsters >= 10 && shotgun == 1);
}

// ---- The game --------------------------------------------------------------------

static int has_event(const cz_game* g, int snd) {
    for (int i = 0; i < g->nevents; ++i)
        if (g->events[i].snd == snd) return 1;
    return 0;
}

// Runs the game for seconds at 60 updates a second, recording events
static int run(cz_game* g, const cz_input* in, float seconds, int want_snd) {
    int heard = 0;
    for (int i = 0; i < (int)(seconds * 60.0f); ++i) {
        cz_game_update(g, in, 1.0f / 60.0f);
        if (want_snd >= 0 && has_event(g, want_snd)) heard = 1;
    }
    return heard;
}

static const char k_range[] =
    "############\n"
    "#>.....r...#\n"
    "############\n";

static void test_shooting(void) {
    static cz_level lv;
    static cz_game g;
    CHECK(cz_level_parse(&lv, k_range, 0, 0) == 0);
    cz_game_start(&g, &lv, 42);
    CHECK(g.total_enemies == 1 && g.health == CZ_HEALTH_MAX && g.weapon == CZ_WEAPON_PISTOL);
    const int bullets = g.bullets;
    cz_input fire = k_idle;
    fire.fire = 1;
    // The monster is 6 cells ahead: shots alert it, it comes, and dies
    const int died = run(&g, &fire, 4.0f, CZ_SND_ENEMY_DEATH);
    CHECK(died);
    CHECK(g.kills == 1 && g.enemies[0].state == CZ_AI_DEAD);
    CHECK(g.bullets < bullets && g.bullets >= bullets - 13);
    // Holding the trigger fires about three times a second
    CHECK(bullets - g.bullets >= 3);

    // Empty: a click, no bullet
    cz_game_start(&g, &lv, 42);
    g.bullets = 0;
    cz_game_update(&g, &fire, 1.0f / 60.0f);
    CHECK(has_event(&g, CZ_SND_EMPTY) && !has_event(&g, CZ_SND_PISTOL) && g.bullets == 0);

    // Facing away: no hit
    cz_game_start(&g, &lv, 42);
    g.yaw = CZ_PI;
    run(&g, &fire, 0.2f, -1);
    CHECK(g.enemies[0].hp == 40.0f);
}

static void test_monsters(void) {
    static cz_level lv;
    static cz_game g;
    CHECK(cz_level_parse(&lv, k_range, 0, 0) == 0);
    cz_game_start(&g, &lv, 7);
    // It sees the player, comes and bites: the player loses health, and
    // dies if it stands there long enough
    const int alerted = run(&g, &k_idle, 0.6f, CZ_SND_RONDADOR_ALERT);
    CHECK(alerted && g.enemies[0].alerted);
    const int bitten = run(&g, &k_idle, 4.0f, CZ_SND_RONDADOR_ATTACK);
    CHECK(bitten && g.health < CZ_HEALTH_MAX);
    CHECK(g.enemies[0].x > g.px + 0.5f);                        // it stays in front, never inside
    run(&g, &k_idle, 30.0f, -1);
    CHECK(g.state == CZ_STATE_DEAD && g.health == 0);

    // A centinela keeps away and shoots fireballs that hurt
    static const char k_cent[] =
        "##############\n"
        "#>..........c#\n"
        "##############\n";
    CHECK(cz_level_parse(&lv, k_cent, 0, 0) == 0);
    cz_game_start(&g, &lv, 9);
    const int fired = run(&g, &k_idle, 3.0f, CZ_SND_CENTINELA_FIRE);
    CHECK(fired);
    const int hit = run(&g, &k_idle, 4.0f, CZ_SND_FIREBALL_HIT);
    CHECK(hit && g.health < CZ_HEALTH_MAX);
    CHECK(g.enemies[0].x - g.px > 3.0f);                        // it did not come close
}

static void test_items_and_exit(void) {
    static cz_level lv;
    static cz_game g;
    static const char k_items[] =
        "#########\n"
        "#>hbsSX.#\n"
        "#########\n";
    CHECK(cz_level_parse(&lv, k_items, 0, 0) == 0);
    cz_game_start(&g, &lv, 3);
    CHECK(g.total_items == 4);
    cz_input walk = k_idle;
    walk.forward = 1.0f;
    // Health is left when not hurt
    run(&g, &walk, 0.35f, -1);
    CHECK(!g.items[0].taken && g.health == CZ_HEALTH_MAX);
    // Bullets, shells and the shotgun are taken; the shotgun is in hand
    const int bullets = g.bullets;
    run(&g, &walk, 0.9f, -1);
    CHECK(g.items[1].taken && g.bullets == bullets + 20);
    CHECK(g.items[2].taken && g.items[3].taken && g.has_shotgun && g.weapon == CZ_WEAPON_SHOTGUN && g.shells == 16);
    // Then the exit
    const int out = run(&g, &walk, 1.0f, CZ_SND_EXIT);
    CHECK(out && g.state == CZ_STATE_WON && g.items_taken == 3);

    // Health when hurt, never above the maximum
    cz_game_start(&g, &lv, 3);
    g.health = 90;
    run(&g, &walk, 0.35f, -1);
    CHECK(g.items[0].taken && g.health == CZ_HEALTH_MAX);

    // Weapons: no shotgun, no switch; with it, 2 and Q switch
    cz_game_start(&g, &lv, 3);
    cz_input sel = k_idle;
    sel.weapon = 2;
    cz_game_update(&g, &sel, 0.01f);
    CHECK(g.weapon == CZ_WEAPON_PISTOL);
    g.has_shotgun = 1;
    cz_game_update(&g, &sel, 0.01f);
    CHECK(g.weapon == CZ_WEAPON_SHOTGUN && has_event(&g, CZ_SND_SWITCH));
    sel.weapon = 3;
    cz_game_update(&g, &sel, 0.01f);
    CHECK(g.weapon == CZ_WEAPON_PISTOL);
}

// ---- The renderer ------------------------------------------------------------------

// Each face of a box, at any angle, is counter-clockwise from outside: its
// normal (b - a) x (c - a) points away from the centre
static void test_box_winding(void) {
    kos_g3d_vertex_t v[24];
    for (int k = 0; k < 8; ++k) {
        const float yaw = (float)k * 0.8f;
        CHECK(cz_render_box_debug(v, 2.0f, 1.0f, 3.0f, 0.5f, 0.25f, 0.75f, yaw) == 6);
        for (int f = 0; f < 6; ++f) {
            const kos_g3d_vertex_t* a = &v[4 * f];
            double p[4][3];
            for (int i = 0; i < 4; ++i) {
                p[i][0] = a[i].x / 65536.0;
                p[i][1] = a[i].y / 65536.0;
                p[i][2] = a[i].z / 65536.0;
            }
            const double u[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
            const double w[3] = { p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
            const double n[3] = { u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0] };
            const double c[3] = { (p[0][0] + p[2][0]) / 2 - 2.0, (p[0][1] + p[2][1]) / 2 - 1.0, (p[0][2] + p[2][2]) / 2 - 3.0 };
            CHECK(n[0] * c[0] + n[1] * c[1] + n[2] * c[2] > 0.0);
        }
    }
}

static uint32_t g_atlas[CZ_ATLAS_SIZE * CZ_ATLAS_SIZE];

static uint32_t atlas_at(int tx, int ty, int x, int y) {
    return g_atlas[(ty * CZ_TILE + y) * CZ_ATLAS_SIZE + tx * CZ_TILE + x];
}

static void test_atlas(void) {
    cz_atlas_build(g_atlas);
    // The kinds look different from each other
    for (int a = 0; a < CZ_TEX_COUNT; ++a)
        for (int b = a + 1; b < CZ_TEX_COUNT; ++b) {
            int ax, ay, bx, by, differ = 0;
            cz_atlas_tile(a, &ax, &ay);
            cz_atlas_tile(b, &bx, &by);
            CHECK(ax != bx || ay != by);
            for (int y = 0; y < CZ_TILE && !differ; ++y)
                for (int x = 0; x < CZ_TILE; ++x)
                    if (atlas_at(ax, ay, x, y) != atlas_at(bx, by, x, y)) { differ = 1; break; }
            CHECK(differ);
        }
    // The floor: the same tile all around its own, nothing left unpainted
    int fx, fy, copies = 1, unpainted = 0;
    cz_atlas_tile(CZ_TEX_FLOOR, &fx, &fy);
    for (int by = -1; by <= 1; ++by)
        for (int bx = -1; bx <= 1; ++bx)
            for (int y = 0; y < CZ_TILE; ++y)
                for (int x = 0; x < CZ_TILE; ++x) copies &= atlas_at(fx + bx, fy + by, x, y) == atlas_at(fx, fy, x, y);
    CHECK(copies);
    for (int k = 0; k < CZ_TEX_COUNT; ++k) {
        int tx, ty;
        cz_atlas_tile(k, &tx, &ty);
        for (int y = 0; y < CZ_TILE; ++y)
            for (int x = 0; x < CZ_TILE; ++x) unpainted += atlas_at(tx, ty, x, y) == 0xFF00FF;
    }
    CHECK(unpainted == 0);
    // Texture coordinates stay inside their tile
    for (int k = 0; k < CZ_TEX_COUNT; ++k) {
        int32_t u0, v0, u1, v1;
        int tx, ty;
        cz_atlas_uv(k, &u0, &v0, &u1, &v1);
        cz_atlas_tile(k, &tx, &ty);
        CHECK(u0 > tx * 8192 && u1 < (tx + 1) * 8192 && v0 > ty * 8192 && v1 < (ty + 1) * 8192);
    }
    // The floor's coordinates: a tile per cell, continuous into the copies
    int32_t u, v, u2, v2;
    cz_atlas_floor_uv(0.0f, 0.0f, &u, &v);
    CHECK(u == fx * 8192 && v == fy * 8192);
    cz_atlas_floor_uv(1.0f, -1.0f, &u2, &v2);
    CHECK(u2 == u + 8192 && v2 == v - 8192);
    cz_atlas_floor_uv(0.25f, 0.5f, &u2, &v2);
    CHECK(u2 == u + 2048 && v2 == v + 4096);
}

// ---- Light ------------------------------------------------------------------------------

static float brightness(uint32_t c) { return (float)(((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255)) / 765.0f; }

static void test_light(void) {
    static cz_level lv;
    static cz_lightmap lm;
    // A room with a lamp and a pillar east of it
    static const char room[] =
        "###########\n"
        "#>........#\n"
        "#.........#\n"
        "#..*..#...#\n"
        "#.........#\n"
        "#.........#\n"
        "###########\n";
    CHECK(cz_level_parse(&lv, room, 0, 0) == 0);
    cz_light_build(&lm, &lv);
    CHECK(lm.nlamps == 1 && lm.rays > 0);
    // Under the lamp, brighter than in a corner far from it
    const float under = brightness(lm.floor[2 * 3 + 1][2 * 3 + 1]);
    const float corner = brightness(lm.floor[2 * 5 + 1][2 * 9 + 1]);
    CHECK(under > 0.6f && corner < under * 0.6f);
    // Behind the pillar (cell 6, 3): darker than the same room without it,
    // and the shadow's edge is soft: in between, values in between
    static cz_level open_lv;
    static cz_lightmap open_lm;
    CHECK(cz_level_parse(&open_lv, room, 0, 0) == 0);
    open_lv.cell[3][6] = CZ_CELL_EMPTY;
    cz_light_build(&open_lm, &open_lv);
    float most = 0.0f;
    int partial = 0;
    float diff[2 * 6 + 1];
    for (int j = 2; j <= 2 * 6 - 2; ++j) {
        diff[j] = brightness(open_lm.floor[j][2 * 8]) - brightness(lm.floor[j][2 * 8]);
        most = cz_maxf(most, diff[j]);
    }
    for (int j = 2; j <= 2 * 6 - 2; ++j) partial += diff[j] > most * 0.15f && diff[j] < most * 0.85f;
    const float shadow = brightness(lm.floor[2 * 3 + 1][2 * 8]), lit = brightness(open_lm.floor[2 * 3 + 1][2 * 8]);
    printf("  light: under the lamp %.2f, far corner %.2f; at x 8, z 3.5: %.2f in the shadow, %.2f without the pillar\n",
           under, corner, shadow, lit);
    CHECK(most > 0.05f && diff[2 * 3 + 1] > most * 0.9f);
    CHECK(partial >= 1);
    // Not black: the ambient light
    CHECK(shadow > 0.08f);
    // Walls: the foot of a wall darker than its middle; a wall facing the
    // lamp brighter than the same wall's far end
    const uint32_t* w = lm.wall[5][3][2][1];                 // cell (3, 5), side +z: the south wall
    CHECK(brightness(w[0]) < brightness(w[1]));
    CHECK(brightness(lm.wall[5][3][2][1][1]) > 0.0f);
    // Every wall face next to an empty cell has its light, the inside of the
    // walls none
    int missing = 0;
    for (int z = 0; z < lv.h; ++z)
        for (int x = 0; x < lv.w; ++x)
            for (int d = 0; d < 4; ++d) {
                if (cz_level_solid(&lv, x, z) || !cz_level_solid(&lv, x + cz_side_dx[d], z + cz_side_dz[d])) continue;
                for (int a = 0; a < 3; ++a)
                    for (int h = 0; h < 3; ++h) missing += lm.wall[z][x][d][a][h] == 0;
            }
    CHECK(missing == 0);
    CHECK(lm.floor[2 * 3 + 1][2 * 6 + 1] == 0);               // inside the pillar
    // Between the samples, the floor's light is interpolated; on them, equal
    const cz_rgb at = cz_light_floor(&lm, 3.5f, 3.5f), s = cz_rgb_unpack(lm.floor[7][7]);
    CHECK(cz_absf(at.r - s.r) < 0.003f && cz_absf(at.g - s.g) < 0.003f && cz_absf(at.b - s.b) < 0.003f);
    const cz_rgb mid = cz_light_floor(&lm, 3.75f, 3.5f);
    const cz_rgb s2 = cz_rgb_unpack(lm.floor[7][8]);
    CHECK(cz_absf(mid.r - (s.r + s2.r) * 0.5f) < 0.003f);
    // Packing
    const cz_rgb big = { 2.0f, -1.0f, 0.5f };
    CHECK(cz_rgb_pack(big) == 0xFF0080u);

    // The built-in level: its lamps and exit lights, all found
    CHECK(cz_level_parse(&lv, cz_map_fundicion, 0, 0) == 0);
    cz_light_build(&lm, &lv);
    int exits = 0;
    for (int z = 0; z < lv.h; ++z)
        for (int x = 0; x < lv.w; ++x) exits += lv.floor[z][x] == CZ_FLOOR_EXIT;
    CHECK(lm.nlamps == 11 + exits);
    printf("  built-in level: %d lights, %u rays\n", lm.nlamps, lm.rays);
}

static float mean_brightness(const uint32_t* px, int n) {
    double sum = 0;
    for (int i = 0; i < n; ++i) sum += brightness(px[i]);
    return (float)(sum / n);
}

#define FW 320
#define FH 240
static uint32_t g_color[FW * FH], g_depth[FW * FH];

static void write_ppm(const char* name) {
    const char* dir = getenv("CZ_TEST_PPM");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", FW, FH);
    for (int i = 0; i < FW * FH; ++i) {
        const unsigned char rgb[3] = { (unsigned char)(g_color[i] >> 16), (unsigned char)(g_color[i] >> 8), (unsigned char)g_color[i] };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static int count_color(uint32_t c) {
    int n = 0;
    for (int i = 0; i < FW * FH; ++i) n += (g_color[i] & 0xFFFFFF) == c;
    return n;
}

static void test_render(void) {
    static cz_level lv;
    static cz_game g;
    static kos_g3d_context_t ctx;
    CHECK(cz_level_parse(&lv, cz_map_fundicion, 0, 0) == 0);
    cz_atlas_build(g_atlas);
    const kos_g3d_texture_t atlas = { g_atlas, CZ_ATLAS_SIZE, CZ_ATLAS_SIZE, CZ_ATLAS_SIZE * 4 };
    const kos_g3d_target_t target = { g_color, FW, FH, FW * 4 };
    kos_g3d_options_t opts = { sizeof opts, KOS_G3D_MODE_SOFTWARE, 0 };
    kos_g3d_backend_info_t info;
    memset(&info, 0, sizeof info);
    info.struct_size = sizeof info;
    CHECK(kos_g3d_init_ex(&ctx, &target, g_depth, sizeof g_depth, &opts, &info) == KOS_GFX_OK);

    cz_game_start(&g, &lv, 5);
    cz_view view = { FW, FH, CZ_SCREEN_TITLE, 1.0f, 0, "CPU", 1, 0 };
    cz_render_stats st;
    CHECK(cz_render_frame(&ctx, &g, &atlas, &view, &st) == KOS_GFX_OK);
    CHECK(st.cells > 10 && st.world_quads > 30 && st.hud_quads > 100);
    CHECK(count_color(0xE07020) > 300);                          // the title
    write_ppm("ceniza_title");

    // Playing: the start room, looking east down the corridor
    view.screen = CZ_SCREEN_PLAY;
    CHECK(cz_render_frame(&ctx, &g, &atlas, &view, &st) == KOS_GFX_OK);
    CHECK(st.world_quads > 30 && st.thing_quads >= 6);
    // Floor, walls and ceiling cover the screen: no fog colour left over
    CHECK(count_color(CZ_FOG_COLOR) < FW * FH / 50);
    CHECK(count_color(0x70E070) > 20);                           // health, in green
    CHECK(count_color(0xE0E0D0) >= 4);                           // the crosshair
    write_ppm("ceniza_play");

    // In the metal hall, facing two monsters, shooting
    g.px = 13.0f; g.pz = 4.5f; g.yaw = 0.0f; g.flash_t = 0.05f; g.recoil = 1.0f;
    CHECK(cz_render_frame(&ctx, &g, &atlas, &view, &st) == KOS_GFX_OK);
    CHECK(st.thing_quads > 40);
    write_ppm("ceniza_hall");
    // The flash lights the hall: the same view without it is darker
    const float flash = mean_brightness(g_color, FW * FH);
    g.flash_t = 0.0f;
    CHECK(cz_render_frame(&ctx, &g, &atlas, &view, &st) == KOS_GFX_OK);
    const float dark = mean_brightness(g_color, FW * FH);
    printf("  mean brightness of the hall: %.3f, with the muzzle flash %.3f\n", dark, flash);
    CHECK(flash > dark * 1.1f);

    // Up close: monsters made of many shapes, posed in every way; the faces
    // the models leave out are only ones gfx3d would drop: the picture is
    // the same with them kept
    {
        static uint32_t first[FW * FH];
        static cz_game close;
        close = g;
        close.flash_t = 0.0f;
        int worst = 0, near_quads = 0, far_quads = 0;
        for (int kind = 0; kind < 2; ++kind) {
            int found = -1;
            for (int i = 0; i < g.nenemies && found < 0; ++i)
                if (g.enemies[i].kind == (kind ? CZ_ENEMY_CENTINELA : CZ_ENEMY_RONDADOR)) found = i;
            CHECK(found >= 0);
            if (found < 0) continue;
            close.nenemies = 1;
            close.enemies[0] = g.enemies[found];
            for (int pose = 0; pose < 12; ++pose) {
                cz_enemy* e = &close.enemies[0];
                e->x = close.px + 1.1f + 0.1f * (float)(pose % 3);
                e->z = close.pz + 0.25f * (float)(pose % 3 - 1);
                e->yaw = (float)pose * 0.55f;
                e->anim = (float)pose * 0.7f;
                e->state = pose < 4 ? CZ_AI_CHASE : pose < 8 ? CZ_AI_ATTACK : CZ_AI_DEAD;
                e->attack_t = pose < 8 ? 0.85f + 0.1f * (float)(pose % 4) : 0.0f;
                e->dead_t = 0.15f * (float)(pose - 7);
                e->hurt_t = pose == 5 ? 0.1f : 0.0f;
                close.weapon = pose % 2 ? CZ_WEAPON_SHOTGUN : CZ_WEAPON_PISTOL;
                close.fire_t = 0.1f * (float)(pose % 9);
                close.recoil = pose % 3 == 0 ? 0.8f : 0.0f;
                CHECK(cz_render_frame(&ctx, &close, &atlas, &view, &st) == KOS_GFX_OK);
                if ((int)st.thing_quads > worst) worst = (int)st.thing_quads;
                if (pose == 0) near_quads = (int)st.thing_quads;
                memcpy(first, g_color, sizeof first);
                cz_render_debug_keep_back(1);
                CHECK(cz_render_frame(&ctx, &close, &atlas, &view, &st) == KOS_GFX_OK);
                cz_render_debug_keep_back(0);
                int differ = 0;
                for (int i = 0; i < FW * FH; ++i) differ += first[i] != g_color[i];
                CHECK(differ == 0);
                if (differ) printf("  kind %d pose %d: %d pixels differ with the back faces kept\n", kind, pose, differ);
                if (kind == 0 && pose == 1) write_ppm("ceniza_rondador");
                if (kind == 1 && pose == 1) write_ppm("ceniza_centinela");
            }
            // Far away, the same monster is a few boxes (less what the items take)
            close.nenemies = 0;
            CHECK(cz_render_frame(&ctx, &close, &atlas, &view, &st) == KOS_GFX_OK);
            const int none = (int)st.thing_quads;
            close.nenemies = 1;
            close.enemies[0].state = CZ_AI_CHASE;
            close.enemies[0].x = close.px + 9.0f;
            close.enemies[0].z = close.pz;
            CHECK(cz_render_frame(&ctx, &close, &atlas, &view, &st) == KOS_GFX_OK);
            far_quads = (int)st.thing_quads - none;
            near_quads -= none;
            printf("  %s: %d quads near, %d far\n", kind ? "centinela" : "rondador", near_quads, far_quads);
            CHECK(near_quads > 2 * far_quads);
        }
        printf("  most quads of things up close: %d\n", worst);
    }

    // With the shotgun, hurt
    g.weapon = CZ_WEAPON_SHOTGUN; g.has_shotgun = 1; g.flash_t = 0.0f; g.damage_t = 1.0f; g.hurt_dir = 1.0f;
    g.health = 20;
    CHECK(cz_render_frame(&ctx, &g, &atlas, &view, &st) == KOS_GFX_OK);
    CHECK(count_color(0xA00000) > FW * 4);
    CHECK(count_color(0xF04030) > 20);                           // low health in red
    write_ppm("ceniza_hurt");

    // Dead and won
    g.state = CZ_STATE_DEAD; g.state_t = 2.0f;
    view.screen = CZ_SCREEN_DEAD;
    CHECK(cz_render_frame(&ctx, &g, &atlas, &view, &st) == KOS_GFX_OK);
    CHECK(count_color(0xE02020) > 100);
    write_ppm("ceniza_dead");
    g.state = CZ_STATE_WON; g.px = 38.5f; g.pz = 23.5f; g.yaw = CZ_HALF_PI;
    view.screen = CZ_SCREEN_WON;
    CHECK(cz_render_frame(&ctx, &g, &atlas, &view, &st) == KOS_GFX_OK);
    CHECK(count_color(0x60FFD0) > 100);
    write_ppm("ceniza_won");

    // Anywhere in the level, any direction: the frame fits the buffers
    int worst = 0;
    for (int z = 0; z < lv.h; ++z)
        for (int x = 0; x < lv.w; ++x) {
            if (cz_level_solid(&lv, x, z)) continue;
            for (int k = 0; k < 4; ++k) {
                g.px = x + 0.5f; g.pz = z + 0.5f; g.yaw = (float)k * CZ_HALF_PI;
                g.state = CZ_STATE_PLAYING;
                view.screen = CZ_SCREEN_PLAY;
                CHECK(cz_render_frame(&ctx, &g, &atlas, &view, &st) == KOS_GFX_OK);
                if ((int)st.world_quads > worst) worst = (int)st.world_quads;
            }
        }
    CHECK(worst < 4096);
    printf("  most world quads in a frame: %d\n", worst);
    kos_g3d_destroy(&ctx);
}

// ---- Sound ----------------------------------------------------------------------------

static int16_t g_bank[2 * 48000 * 10];
static int16_t g_out[2 * 4800];

static void test_audio(void) {
    static cz_mixer m;
    CHECK(cz_audio_bank_samples(48000) <= sizeof g_bank / sizeof g_bank[0]);
    CHECK(cz_mix_init(&m, 48000, g_bank, 1000) != 0);            // too small
    CHECK(cz_mix_init(&m, 48000, g_bank, sizeof g_bank / sizeof g_bank[0]) == 0);
    for (int s = 0; s < CZ_SND_COUNT; ++s) {
        int peak = 0;
        for (uint32_t i = 0; i < m.bank[s].frames; ++i) peak = abs(m.bank[s].data[i]) > peak ? abs(m.bank[s].data[i]) : peak;
        CHECK(m.bank[s].frames > 48000 / 20 && peak > 8000 && peak <= 32767);
        CHECK(abs(m.bank[s].data[m.bank[s].frames - 1]) < 400);   // fades out
    }
    // Only the left channel
    m.music_on = 0;
    cz_mix_play(&m, CZ_SND_PISTOL, 1.0f, 0.0f);
    cz_mix_render(&m, g_out, 4800);
    long left = 0, right = 0;
    for (int i = 0; i < 4800; ++i) { left += abs(g_out[2 * i]); right += abs(g_out[2 * i + 1]); }
    CHECK(left > 1000000 && right == 0);
    // It ends, and then there is silence
    for (int k = 0; k < 3; ++k) cz_mix_render(&m, g_out, 4800);
    left = 0;
    for (int i = 0; i < 4800; ++i) left += abs(g_out[2 * i]);
    CHECK(left == 0 && m.voices[0].snd < 0);
    // Many at once: loud, but never wrapped around
    for (int i = 0; i < 40; ++i) cz_mix_play(&m, CZ_SND_PICKUP_HEALTH, 1.0f, 1.0f);   // tones: a jump from + to - could only be a wrap
    cz_mix_render(&m, g_out, 4800);
    int busy = 0;
    for (int i = 0; i < CZ_MIX_VOICES; ++i) busy += m.voices[i].snd >= 0;
    CHECK(busy == CZ_MIX_VOICES);
    int peak = 0, sign_flips = 0;
    for (int i = 1; i < 4800; ++i) {
        peak = abs(g_out[2 * i]) > peak ? abs(g_out[2 * i]) : peak;
        if ((g_out[2 * i] > 30000 && g_out[2 * i - 2] < -30000) || (g_out[2 * i] < -30000 && g_out[2 * i - 2] > 30000)) ++sign_flips;
    }
    if (!(peak > 25000 && peak <= 32000 && sign_flips == 0)) printf("  peak %d, flips %d\n", peak, sign_flips);
    CHECK(peak > 25000 && peak <= 32000 && sign_flips == 0);
    // Music alone plays something
    CHECK(cz_mix_init(&m, 44100, g_bank, sizeof g_bank / sizeof g_bank[0]) == 0);
    long music = 0;
    for (int k = 0; k < 20; ++k) {
        cz_mix_render(&m, g_out, 4410);
        for (int i = 0; i < 4410; ++i) music += abs(g_out[2 * i]);
    }
    CHECK(music > 20L * 4410 * 300);

    // Where a sound comes from
    float gl, gr, nl, nr, fl, fr, ol, orr;
    cz_spatial(5.0f, 5.0f, 0.0f, 5.0f, 8.0f, 0, &gl, &gr);      // facing east, the source south: right
    CHECK(gr > gl * 2.0f);
    cz_spatial(5.0f, 5.0f, 0.0f, 5.0f, 2.0f, 0, &gl, &gr);      // north: left
    CHECK(gl > gr * 2.0f);
    cz_spatial(5.0f, 5.0f, 0.0f, 7.0f, 5.0f, 0, &nl, &nr);      // ahead: centred
    CHECK(fabsf(nl - nr) < 1e-4f);
    cz_spatial(5.0f, 5.0f, 0.0f, 20.0f, 5.0f, 0, &fl, &fr);
    CHECK(fl < nl * 0.3f);
    cz_spatial(5.0f, 5.0f, 0.0f, 7.0f, 5.0f, 1, &ol, &orr);
    CHECK(ol < nl && ol > nl * 0.3f);
}

int main(void) {
    test_math();
    test_level();
    test_builtin_level();
    test_shooting();
    test_monsters();
    test_items_and_exit();
    test_box_winding();
    test_atlas();
    test_light();
    test_render();
    test_audio();
    printf("ceniza: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
