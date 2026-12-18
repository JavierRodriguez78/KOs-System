// Ceniza: the game rules (see cz_game.h)
#include "cz_game.h"

#define CZ_RONDADOR_RADIUS  0.30f
#define CZ_CENTINELA_RADIUS 0.34f
#define CZ_SHOT_SPEED       6.0f

static void cz_clear(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    while (n--) *b++ = 0;
}

static void cz_event_add(cz_game* g, int snd, int spatial, float x, float z) {
    if (g->nevents >= CZ_MAX_EVENTS) return;
    cz_event* e = &g->events[g->nevents++];
    e->snd = snd;
    e->spatial = spatial;
    e->x = x;
    e->z = z;
}

static void cz_message(cz_game* g, const char* text) {
    uint32_t i = 0;
    for (; text[i] && i + 1 < sizeof g->msg; ++i) g->msg[i] = text[i];
    g->msg[i] = 0;
    g->msg_t = 2.0f;
}

static void cz_particle_add(cz_game* g, float x, float y, float z, float spread, float up, uint32_t color,
                            float life, float size) {
    cz_particle* p = &g->particles[g->next_particle];
    g->next_particle = (g->next_particle + 1) % CZ_MAX_PARTICLES;
    p->x = x;
    p->y = y;
    p->z = z;
    p->vx = (cz_randf(&g->rng) - 0.5f) * spread;
    p->vz = (cz_randf(&g->rng) - 0.5f) * spread;
    p->vy = up * (0.5f + cz_randf(&g->rng));
    p->life = p->max_life = life * (0.7f + 0.6f * cz_randf(&g->rng));
    p->size = size;
    p->color = color;
}

void cz_game_start(cz_game* g, const cz_level* lv, uint32_t seed) {
    cz_clear(g, sizeof *g);
    g->lv = lv;
    g->rng.s = seed ? seed : 1u;
    g->px = lv->start_x;
    g->pz = lv->start_z;
    g->yaw = lv->start_yaw;
    g->health = CZ_HEALTH_MAX;
    g->bullets = 40;
    g->weapon = CZ_WEAPON_PISTOL;
    for (int i = 0; i < lv->nspawns; ++i) {
        const cz_spawn* s = &lv->spawns[i];
        const float x = s->x + 0.5f, z = s->z + 0.5f;
        if (s->type == CZ_SPAWN_RONDADOR || s->type == CZ_SPAWN_CENTINELA) {
            if (g->nenemies >= CZ_MAX_ENEMIES) continue;
            cz_enemy* e = &g->enemies[g->nenemies++];
            e->kind = s->type == CZ_SPAWN_RONDADOR ? CZ_ENEMY_RONDADOR : CZ_ENEMY_CENTINELA;
            e->state = CZ_AI_IDLE;
            e->x = x;
            e->z = z;
            e->yaw = cz_atan2f(g->pz - z, g->px - x);
            e->hp = e->kind == CZ_ENEMY_RONDADOR ? 40.0f : 70.0f;
            e->think_t = cz_randf(&g->rng) * 0.3f;
            e->anim = cz_randf(&g->rng) * 6.0f;
            e->strafe = (cz_rand(&g->rng) & 1) ? 1.0f : -1.0f;
            ++g->total_enemies;
        } else {
            if (g->nitems >= CZ_MAX_ITEMS) continue;
            cz_item* it = &g->items[g->nitems++];
            it->kind = s->type == CZ_SPAWN_HEALTH ? CZ_ITEM_HEALTH
                     : s->type == CZ_SPAWN_BULLETS ? CZ_ITEM_BULLETS
                     : s->type == CZ_SPAWN_SHELLS ? CZ_ITEM_SHELLS
                     : s->type == CZ_SPAWN_SHOTGUN ? CZ_ITEM_SHOTGUN : CZ_ITEM_LAMP;
            it->x = x;
            it->z = z;
            if (it->kind != CZ_ITEM_LAMP) ++g->total_items;
        }
    }
}

// ---- The player ------------------------------------------------------------

static void cz_hurt_player(cz_game* g, int damage, float from_x, float from_z) {
    if (g->state != CZ_STATE_PLAYING) return;
    g->health -= damage;
    g->damage_t = cz_minf(1.0f, g->damage_t + (float)damage / 25.0f + 0.3f);
    const float dx = from_x - g->px, dz = from_z - g->pz;
    const float d = cz_sqrtf(dx * dx + dz * dz);
    if (d > 1e-3f) g->hurt_dir = (dx * -cz_sinf(g->yaw) + dz * cz_cosf(g->yaw)) / d;
    if (g->health <= 0) {
        g->health = 0;
        g->state = CZ_STATE_DEAD;
        g->state_t = 0.0f;
        cz_event_add(g, CZ_SND_PLAYER_DEATH, 0, 0.0f, 0.0f);
    } else {
        cz_event_add(g, CZ_SND_PLAYER_HURT, 0, 0.0f, 0.0f);
    }
}

static void cz_hurt_enemy(cz_game* g, cz_enemy* e, float damage) {
    e->hp -= damage;
    e->hurt_t = 0.12f;
    e->alerted = 1;
    if (e->hp <= 0.0f) {
        e->state = CZ_AI_DEAD;
        e->dead_t = 0.0f;
        ++g->kills;
        cz_event_add(g, CZ_SND_ENEMY_DEATH, 1, e->x, e->z);
        for (int i = 0; i < 10; ++i)
            cz_particle_add(g, e->x, 0.5f, e->z, 2.5f, 2.0f, 0x8A1010, 0.9f, 0.035f);
        return;
    }
    const float chance = e->kind == CZ_ENEMY_RONDADOR ? 0.45f : 0.25f;
    if (e->state != CZ_AI_PAIN && cz_randf(&g->rng) < chance) {
        e->state = CZ_AI_PAIN;
        e->pain_t = 0.3f;
        cz_event_add(g, CZ_SND_ENEMY_PAIN, 1, e->x, e->z);
    }
}

// Monsters that hear a shot: close ones always, far ones if they see it
static void cz_alert_by_noise(cz_game* g) {
    int sounds = 0;
    for (int i = 0; i < g->nenemies; ++i) {
        cz_enemy* e = &g->enemies[i];
        if (e->alerted || e->state == CZ_AI_DEAD) continue;
        const float dx = e->x - g->px, dz = e->z - g->pz;
        const float d2 = dx * dx + dz * dz;
        if (d2 < 7.0f * 7.0f || (d2 < 16.0f * 16.0f && cz_level_los(g->lv, g->px, g->pz, e->x, e->z))) {
            e->alerted = 1;
            if (sounds++ < 2)
                cz_event_add(g, e->kind == CZ_ENEMY_RONDADOR ? CZ_SND_RONDADOR_ALERT : CZ_SND_CENTINELA_ALERT,
                             1, e->x, e->z);
        }
    }
}

// One bullet or pellet along angle a: the nearest monster before the wall
static void cz_hitscan(cz_game* g, float a, float damage, int ricochet_sound) {
    const float dx = cz_cosf(a), dz = cz_sinf(a);
    const float wall = cz_level_ray(g->lv, g->px, g->pz, dx, dz, 48.0f, 0, 0);
    cz_enemy* best = 0;
    float best_t = wall;
    for (int i = 0; i < g->nenemies; ++i) {
        cz_enemy* e = &g->enemies[i];
        if (e->state == CZ_AI_DEAD) continue;
        const float r = e->kind == CZ_ENEMY_RONDADOR ? CZ_RONDADOR_RADIUS : CZ_CENTINELA_RADIUS;
        const float ex = e->x - g->px, ez = e->z - g->pz;
        const float t = ex * dx + ez * dz;
        if (t <= 0.0f || t >= best_t) continue;
        const float perp2 = ex * ex + ez * ez - t * t;
        if (perp2 < r * r) { best = e; best_t = t; }
    }
    const float hx = g->px + dx * (best_t - 0.03f), hz = g->pz + dz * (best_t - 0.03f);
    const float hy = CZ_EYE_HEIGHT + (cz_randf(&g->rng) - 0.5f) * 0.1f;
    if (best) {
        for (int i = 0; i < 4; ++i) cz_particle_add(g, hx, hy, hz, 1.6f, 1.2f, 0xB01818, 0.6f, 0.03f);
        cz_hurt_enemy(g, best, damage);
    } else if (wall < 48.0f) {
        for (int i = 0; i < 3; ++i) cz_particle_add(g, hx, hy, hz, 1.2f, 1.0f, 0xFFD060, 0.35f, 0.02f);
        if (ricochet_sound) cz_event_add(g, CZ_SND_RICOCHET, 1, hx, hz);
    }
}

static void cz_select(cz_game* g, int weapon) {
    if (weapon == g->weapon) return;
    if (weapon == CZ_WEAPON_SHOTGUN && !g->has_shotgun) return;
    g->weapon = weapon;
    g->switch_t = 0.3f;
    cz_event_add(g, CZ_SND_SWITCH, 0, 0.0f, 0.0f);
}

static void cz_fire(cz_game* g) {
    if (g->weapon == CZ_WEAPON_SHOTGUN && g->shells <= 0 && g->bullets > 0) {
        cz_select(g, CZ_WEAPON_PISTOL);
        return;
    }
    if (g->weapon == CZ_WEAPON_PISTOL) {
        if (g->bullets <= 0) {
            cz_event_add(g, CZ_SND_EMPTY, 0, 0.0f, 0.0f);
            g->fire_t = 0.4f;
            return;
        }
        --g->bullets;
        cz_hitscan(g, g->yaw + (cz_randf(&g->rng) - 0.5f) * 0.024f, (float)cz_rand_range(&g->rng, 12, 18),
                   cz_randf(&g->rng) < 0.3f);
        g->fire_t = 0.32f;
        g->flash_t = 0.06f;
        cz_event_add(g, CZ_SND_PISTOL, 0, 0.0f, 0.0f);
    } else {
        if (g->shells <= 0) {
            cz_event_add(g, CZ_SND_EMPTY, 0, 0.0f, 0.0f);
            g->fire_t = 0.4f;
            return;
        }
        --g->shells;
        for (int i = 0; i < 7; ++i)
            cz_hitscan(g, g->yaw + (cz_randf(&g->rng) - 0.5f) * 0.18f, (float)cz_rand_range(&g->rng, 6, 10), 0);
        g->fire_t = 0.85f;
        g->flash_t = 0.08f;
        cz_event_add(g, CZ_SND_SHOTGUN, 0, 0.0f, 0.0f);
    }
    g->recoil = 1.0f;
    cz_alert_by_noise(g);
}

static void cz_pickups(cz_game* g) {
    for (int i = 0; i < g->nitems; ++i) {
        cz_item* it = &g->items[i];
        if (it->taken || it->kind == CZ_ITEM_LAMP) continue;
        const float dx = it->x - g->px, dz = it->z - g->pz;
        if (dx * dx + dz * dz > 0.55f * 0.55f) continue;
        int took = 0;
        switch (it->kind) {
            case CZ_ITEM_HEALTH:
                if (g->health < CZ_HEALTH_MAX) {
                    g->health = g->health + 25 > CZ_HEALTH_MAX ? CZ_HEALTH_MAX : g->health + 25;
                    cz_message(g, "+25 SALUD");
                    cz_event_add(g, CZ_SND_PICKUP_HEALTH, 0, 0.0f, 0.0f);
                    took = 1;
                }
                break;
            case CZ_ITEM_BULLETS:
                if (g->bullets < CZ_BULLETS_MAX) {
                    g->bullets = g->bullets + 20 > CZ_BULLETS_MAX ? CZ_BULLETS_MAX : g->bullets + 20;
                    cz_message(g, "+20 BALAS");
                    cz_event_add(g, CZ_SND_PICKUP_AMMO, 0, 0.0f, 0.0f);
                    took = 1;
                }
                break;
            case CZ_ITEM_SHELLS:
                if (g->shells < CZ_SHELLS_MAX) {
                    g->shells = g->shells + 8 > CZ_SHELLS_MAX ? CZ_SHELLS_MAX : g->shells + 8;
                    cz_message(g, "+8 CARTUCHOS");
                    cz_event_add(g, CZ_SND_PICKUP_AMMO, 0, 0.0f, 0.0f);
                    took = 1;
                }
                break;
            case CZ_ITEM_SHOTGUN:
                g->has_shotgun = 1;
                g->shells = g->shells + 8 > CZ_SHELLS_MAX ? CZ_SHELLS_MAX : g->shells + 8;
                cz_message(g, "ESCOPETA!");
                cz_event_add(g, CZ_SND_PICKUP_WEAPON, 0, 0.0f, 0.0f);
                if (g->weapon != CZ_WEAPON_SHOTGUN) {
                    g->weapon = CZ_WEAPON_SHOTGUN;
                    g->switch_t = 0.3f;
                }
                took = 1;
                break;
            default: break;
        }
        if (took) {
            it->taken = 1;
            ++g->items_taken;
            g->pickup_t = 1.0f;
        }
    }
}

static void cz_update_player(cz_game* g, const cz_input* in, float dt) {
    g->yaw = cz_wrap_angle(g->yaw + in->turn * 2.6f * dt + in->look);
    const float c = cz_cosf(g->yaw), s = cz_sinf(g->yaw);
    float mx = c * in->forward - s * in->strafe;
    float mz = s * in->forward + c * in->strafe;
    const float len = cz_sqrtf(mx * mx + mz * mz);
    if (len > 1.0f) { mx /= len; mz /= len; }
    const float speed = in->run ? 4.6f : 3.0f;
    if (len > 0.01f) {
        cz_level_move(g->lv, &g->px, &g->pz, mx * speed * dt, mz * speed * dt, CZ_PLAYER_RADIUS);
        g->bob = cz_minf(1.0f, g->bob + dt * 4.0f);
        g->bob_phase += dt * speed * 3.0f;
    } else {
        g->bob = cz_maxf(0.0f, g->bob - dt * 4.0f);
    }

    if (in->weapon == 1) cz_select(g, CZ_WEAPON_PISTOL);
    else if (in->weapon == 2) cz_select(g, CZ_WEAPON_SHOTGUN);
    else if (in->weapon == 3) cz_select(g, g->weapon == CZ_WEAPON_PISTOL ? CZ_WEAPON_SHOTGUN : CZ_WEAPON_PISTOL);
    if (in->fire && g->fire_t <= 0.0f && g->switch_t <= 0.1f) cz_fire(g);

    cz_pickups(g);
    const int cx = cz_floori(g->px), cz = cz_floori(g->pz);
    if (g->lv->floor[cz][cx] == CZ_FLOOR_EXIT) {
        g->state = CZ_STATE_WON;
        g->state_t = 0.0f;
        cz_event_add(g, CZ_SND_EXIT, 0, 0.0f, 0.0f);
    }
}

// ---- Monsters ----------------------------------------------------------------

static void cz_turn_towards(float* yaw, float target, float rate) {
    const float d = cz_wrap_angle(target - *yaw);
    *yaw = cz_wrap_angle(*yaw + cz_clampf(d, -rate, rate));
}

static void cz_enemy_move(cz_game* g, cz_enemy* e, float dx, float dz) {
    const float r = e->kind == CZ_ENEMY_RONDADOR ? CZ_RONDADOR_RADIUS : CZ_CENTINELA_RADIUS;
    // Keep apart from the others and from the player
    for (int i = 0; i < g->nenemies; ++i) {
        const cz_enemy* o = &g->enemies[i];
        if (o == e || o->state == CZ_AI_DEAD) continue;
        const float ox = e->x - o->x, oz = e->z - o->z;
        const float d2 = ox * ox + oz * oz;
        if (d2 < 0.6f * 0.6f && d2 > 1e-6f) {
            const float d = cz_sqrtf(d2);
            dx += ox / d * (0.6f - d) * 0.5f;
            dz += oz / d * (0.6f - d) * 0.5f;
        }
    }
    cz_level_move(g->lv, &e->x, &e->z, dx, dz, r);
}

static void cz_update_enemy(cz_game* g, cz_enemy* e, float dt) {
    if (e->state == CZ_AI_DEAD) { e->dead_t += dt; return; }
    e->hurt_t = cz_maxf(0.0f, e->hurt_t - dt);
    e->attack_t -= dt;
    e->think_t -= dt;
    const float dx = g->px - e->x, dz = g->pz - e->z;
    const float d = cz_sqrtf(dx * dx + dz * dz);

    if (!e->alerted) {
        e->anim += dt * 0.8f;
        if (e->think_t <= 0.0f) {
            e->think_t = 0.25f + cz_randf(&g->rng) * 0.2f;
            if (g->state == CZ_STATE_PLAYING && d < 18.0f && cz_level_los(g->lv, e->x, e->z, g->px, g->pz)) {
                e->alerted = 1;
                e->state = CZ_AI_CHASE;
                cz_event_add(g, e->kind == CZ_ENEMY_RONDADOR ? CZ_SND_RONDADOR_ALERT : CZ_SND_CENTINELA_ALERT,
                             1, e->x, e->z);
            }
        }
        return;
    }
    if (e->state == CZ_AI_PAIN) {
        e->pain_t -= dt;
        if (e->pain_t > 0.0f) return;
        e->state = CZ_AI_CHASE;
    }
    if (g->state != CZ_STATE_PLAYING) {      // the player is gone: they stand and look
        e->state = CZ_AI_IDLE;
        e->anim += dt * 0.8f;
        return;
    }
    if (d < 1e-4f) return;
    const float ux = dx / d, uz = dz / d;
    cz_turn_towards(&e->yaw, cz_atan2f(dz, dx), 6.0f * dt);

    if (e->kind == CZ_ENEMY_RONDADOR) {
        if (d > 0.85f) {
            e->state = CZ_AI_CHASE;
            cz_enemy_move(g, e, ux * 2.0f * dt, uz * 2.0f * dt);
            e->anim += dt * 9.0f;
            // Reaching the player, it raises its arms first: a moment to react
            if (e->attack_t < 0.4f) e->attack_t = 0.4f;
        } else if (e->attack_t <= 0.0f) {
            e->state = CZ_AI_ATTACK;
            e->attack_t = 1.1f;
            cz_event_add(g, CZ_SND_RONDADOR_ATTACK, 1, e->x, e->z);
            cz_hurt_player(g, cz_rand_range(&g->rng, 5, 10), e->x, e->z);
        }
        if (e->state == CZ_AI_ATTACK && e->attack_t < 0.8f) e->state = CZ_AI_CHASE;
        return;
    }

    // Centinela: keeps its distance, steps aside and shoots
    const int sees = cz_level_los(g->lv, e->x, e->z, g->px, g->pz);
    if (e->think_t <= 0.0f) {
        e->think_t = 0.8f + cz_randf(&g->rng) * 0.8f;
        if (cz_randf(&g->rng) < 0.4f) e->strafe = -e->strafe;
    }
    float mx = 0.0f, mz = 0.0f;
    if (!sees || d > 7.5f) { mx = ux; mz = uz; }
    else if (d < 3.5f) { mx = -ux; mz = -uz; }
    else { mx = -uz * e->strafe * 0.7f; mz = ux * e->strafe * 0.7f; }
    if (mx != 0.0f || mz != 0.0f) {
        cz_enemy_move(g, e, mx * 1.3f * dt, mz * 1.3f * dt);
        e->anim += dt * 5.0f;
    }
    if (e->state == CZ_AI_ATTACK && e->attack_t < 1.2f) e->state = CZ_AI_CHASE;
    if (sees && d < 16.0f && e->attack_t <= 0.0f) {
        for (int i = 0; i < CZ_MAX_SHOTS; ++i) {
            cz_shot* s = &g->shots[i];
            if (s->alive) continue;
            s->alive = 1;
            s->x = e->x + ux * 0.4f;
            s->z = e->z + uz * 0.4f;
            s->dx = ux * CZ_SHOT_SPEED;
            s->dz = uz * CZ_SHOT_SPEED;
            s->life = 4.0f;
            s->damage = cz_rand_range(&g->rng, 7, 12);
            break;
        }
        e->state = CZ_AI_ATTACK;
        e->attack_t = 1.8f + cz_randf(&g->rng);
        cz_event_add(g, CZ_SND_CENTINELA_FIRE, 1, e->x, e->z);
    }
}

static void cz_update_shots(cz_game* g, float dt) {
    for (int i = 0; i < CZ_MAX_SHOTS; ++i) {
        cz_shot* s = &g->shots[i];
        if (!s->alive) continue;
        s->x += s->dx * dt;
        s->z += s->dz * dt;
        s->life -= dt;
        if (cz_randf(&g->rng) < 0.5f) cz_particle_add(g, s->x, 0.45f, s->z, 0.3f, 0.3f, 0xFF7020, 0.25f, 0.025f);
        const float px = g->px - s->x, pz = g->pz - s->z;
        const int hits_player = g->state == CZ_STATE_PLAYING && px * px + pz * pz < 0.35f * 0.35f;
        const int hits_wall = cz_level_solid(g->lv, cz_floori(s->x), cz_floori(s->z));
        if (hits_player || hits_wall || s->life <= 0.0f) {
            s->alive = 0;
            const float bx = hits_wall ? s->x - s->dx * dt : s->x, bz = hits_wall ? s->z - s->dz * dt : s->z;
            for (int k = 0; k < 8; ++k) cz_particle_add(g, bx, 0.45f, bz, 2.0f, 1.5f, 0xFF9030, 0.4f, 0.03f);
            cz_event_add(g, CZ_SND_FIREBALL_HIT, 1, bx, bz);
            if (hits_player) cz_hurt_player(g, s->damage, s->x - s->dx, s->z - s->dz);
        }
    }
}

static void cz_update_particles(cz_game* g, float dt) {
    for (int i = 0; i < CZ_MAX_PARTICLES; ++i) {
        cz_particle* p = &g->particles[i];
        if (p->life <= 0.0f) continue;
        p->life -= dt;
        p->vy -= 7.0f * dt;
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        p->z += p->vz * dt;
        if (p->y < p->size) {
            p->y = p->size;
            p->vy *= -0.3f;
            p->vx *= 0.6f;
            p->vz *= 0.6f;
        }
    }
}

void cz_game_idle(cz_game* g, float dt) {
    g->nevents = 0;
    dt = cz_clampf(dt, 0.0f, 0.05f);
    for (int i = 0; i < g->nenemies; ++i) g->enemies[i].anim += dt * 0.8f;
    cz_update_particles(g, dt);
}

void cz_game_update(cz_game* g, const cz_input* in, float dt) {
    g->nevents = 0;
    dt = cz_clampf(dt, 0.0f, 0.05f);
    if (g->state == CZ_STATE_PLAYING) g->time += dt;
    else g->state_t += dt;

    g->fire_t -= dt;
    g->switch_t = cz_maxf(0.0f, g->switch_t - dt);
    g->recoil = cz_maxf(0.0f, g->recoil - dt * 5.0f);
    g->flash_t = cz_maxf(0.0f, g->flash_t - dt);
    g->damage_t = cz_maxf(0.0f, g->damage_t - dt * 1.5f);
    g->pickup_t = cz_maxf(0.0f, g->pickup_t - dt * 3.0f);
    g->msg_t = cz_maxf(0.0f, g->msg_t - dt);

    if (g->state == CZ_STATE_PLAYING) cz_update_player(g, in, dt);
    for (int i = 0; i < g->nenemies; ++i) cz_update_enemy(g, &g->enemies[i], dt);
    cz_update_shots(g, dt);
    cz_update_particles(g, dt);
}
