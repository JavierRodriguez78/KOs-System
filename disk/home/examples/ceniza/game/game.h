// Ceniza: the game itself, without screen, keys or sound. cz_game_update
// moves everything by dt seconds from an input and leaves what should be
// heard in events[]. Pure logic, tested on the host.
#ifndef CZ_GAME_H
#define CZ_GAME_H

#include "../core/common.h"
#include "level.h"

#define CZ_MAX_ENEMIES   64
#define CZ_MAX_ITEMS     96
#define CZ_MAX_SHOTS     32
#define CZ_MAX_PARTICLES 128
#define CZ_MAX_EVENTS    32

#define CZ_PLAYER_RADIUS 0.22f
#define CZ_EYE_HEIGHT    0.52f
#define CZ_HEALTH_MAX    100
#define CZ_BULLETS_MAX   200
#define CZ_SHELLS_MAX    50

enum { CZ_ENEMY_RONDADOR = 0, CZ_ENEMY_CENTINELA = 1 };
enum { CZ_AI_IDLE = 0, CZ_AI_CHASE, CZ_AI_ATTACK, CZ_AI_PAIN, CZ_AI_DEAD };
enum { CZ_ITEM_HEALTH = 0, CZ_ITEM_BULLETS, CZ_ITEM_SHELLS, CZ_ITEM_SHOTGUN, CZ_ITEM_LAMP };
enum { CZ_WEAPON_PISTOL = 0, CZ_WEAPON_SHOTGUN = 1 };
enum { CZ_STATE_PLAYING = 0, CZ_STATE_DEAD, CZ_STATE_WON };

// Sounds the game asks for
enum {
    CZ_SND_PISTOL = 0,
    CZ_SND_SHOTGUN,
    CZ_SND_EMPTY,
    CZ_SND_SWITCH,
    CZ_SND_RONDADOR_ALERT,
    CZ_SND_RONDADOR_ATTACK,
    CZ_SND_CENTINELA_ALERT,
    CZ_SND_CENTINELA_FIRE,
    CZ_SND_ENEMY_PAIN,
    CZ_SND_ENEMY_DEATH,
    CZ_SND_FIREBALL_HIT,
    CZ_SND_RICOCHET,
    CZ_SND_PLAYER_HURT,
    CZ_SND_PLAYER_DEATH,
    CZ_SND_PICKUP_HEALTH,
    CZ_SND_PICKUP_AMMO,
    CZ_SND_PICKUP_WEAPON,
    CZ_SND_EXIT,
    CZ_SND_COUNT
};

typedef struct cz_event {
    int snd;
    int spatial;            // 0: heard as is (the player's own sounds)
    float x, z;             // where it happens, when spatial
} cz_event;

typedef struct cz_enemy {
    int kind, state;
    float x, z, yaw;
    float hp;
    float think_t;          // until the next look for the player
    float attack_t;         // until it may attack again
    float pain_t;           // stunned while > 0
    float hurt_t;           // flashes white while > 0
    float anim;             // walk cycle
    float dead_t;           // time since it died
    float strafe;           // centinela: -1 or 1, the side it steps to
    int alerted;
} cz_enemy;

typedef struct cz_item {
    int kind;
    float x, z;
    int taken;
} cz_item;

typedef struct cz_shot {    // a centinela's fireball
    int alive;
    float x, z, dx, dz;     // dx, dz: velocity
    float life;
    int damage;
} cz_shot;

typedef struct cz_particle {
    float x, y, z, vx, vy, vz;
    float life, max_life, size;
    uint32_t color;
} cz_particle;

typedef struct cz_input {
    float forward;          // -1..1
    float strafe;           // -1 left .. 1 right
    float turn;             // -1 left .. 1 right (keys)
    float look;             // radians to turn this update (mouse), right positive
    int fire;               // held
    int run;                // held
    int weapon;             // 0 none, 1 pistol, 2 shotgun, 3 the other one
} cz_input;

typedef struct cz_game {
    const cz_level* lv;
    int state;
    float time;             // seconds played
    float state_t;          // seconds since dead or won

    // The player
    float px, pz, yaw;
    float bob_phase, bob;   // walking: phase and how much (0..1)
    int health, bullets, shells;
    int has_shotgun, weapon, pending_weapon;
    float fire_t, recoil, flash_t, switch_t;
    float damage_t, pickup_t;   // screen flashes, 1 -> 0
    float hurt_dir;         // the side the last hit came from: -1 left .. 1 right

    int kills, total_enemies, items_taken, total_items;

    int nenemies, nitems;
    cz_enemy enemies[CZ_MAX_ENEMIES];
    cz_item items[CZ_MAX_ITEMS];
    cz_shot shots[CZ_MAX_SHOTS];
    cz_particle particles[CZ_MAX_PARTICLES];
    int next_particle;

    char msg[40];
    float msg_t;

    cz_rng rng;
    int nevents;
    cz_event events[CZ_MAX_EVENTS];
} cz_game;

// A new game on lv (which must stay valid), the same for the same seed
void cz_game_start(cz_game* g, const cz_level* lv, uint32_t seed);

// Moves everything by dt seconds (at most 0.05 is used at once). Empties
// events[] first
void cz_game_update(cz_game* g, const cz_input* in, float dt);

// Only the things that move by themselves (items turning, particles,
// monsters' idle animation): for the title screen behind the menu
void cz_game_idle(cz_game* g, float dt);

// Shows a short text in the HUD for a moment
void cz_message(cz_game* g, const char* text);

#endif
