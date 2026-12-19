// Ceniza: keys and mouse (see input.h)
#include <string.h>
#include "input.h"

static int cz_key_slot(uint32_t key) {
    switch (key) {
        case KOS_GFX_KEY_UP: return CZ_KEY_UP;
        case KOS_GFX_KEY_DOWN: return CZ_KEY_DOWN;
        case KOS_GFX_KEY_LEFT: return CZ_KEY_LEFT;
        case KOS_GFX_KEY_RIGHT: return CZ_KEY_RIGHT;
        case 'w': return CZ_KEY_W;
        case 'a': return CZ_KEY_A;
        case 's': return CZ_KEY_S;
        case 'd': return CZ_KEY_D;
        case KOS_GFX_KEY_CTRL: return CZ_KEY_CTRL;
        case KOS_GFX_KEY_SPACE: return CZ_KEY_SPACE;
        case KOS_GFX_KEY_SHIFT: return CZ_KEY_SHIFT;
        default: return -1;
    }
}

int cz_controls_event(cz_controls* c, const kos_gfx_event_t* ev, int playing) {
    switch (ev->type) {
        case KOS_GFX_EVENT_CLOSE: return CZ_ASK_CLOSE;
        case KOS_GFX_EVENT_FOCUS_OUT:
            memset(c->held, 0, sizeof c->held);
            c->fire = c->dragging = 0;
            return CZ_ASK_NOTHING;
        case KOS_GFX_EVENT_MOUSE_DOWN:
        case KOS_GFX_EVENT_MOUSE_UP: {
            const int down = ev->type == KOS_GFX_EVENT_MOUSE_DOWN;
            if (KOS_GFX_MOUSE_BUTTON(*ev) == KOS_GFX_BUTTON_LEFT) {
                c->fire = down && playing;
                if (down) return CZ_ASK_CLICK;
            } else if (KOS_GFX_MOUSE_BUTTON(*ev) == KOS_GFX_BUTTON_RIGHT) {
                c->dragging = down;
                c->last_x = KOS_GFX_MOUSE_X(*ev);
            }
            return CZ_ASK_NOTHING;
        }
        case KOS_GFX_EVENT_MOUSE_MOVE:
            if (c->dragging) {
                c->look += (float)(KOS_GFX_MOUSE_X(*ev) - c->last_x) * 0.0065f;
                c->last_x = KOS_GFX_MOUSE_X(*ev);
            }
            return CZ_ASK_NOTHING;
        case KOS_GFX_EVENT_KEY_DOWN:
        case KOS_GFX_EVENT_KEY_UP: break;
        default: return CZ_ASK_NOTHING;
    }
    const int down = ev->type == KOS_GFX_EVENT_KEY_DOWN, slot = cz_key_slot(ev->key);
    if (slot >= 0) c->held[slot] = down;
    if (!down || (ev->flags & KOS_GFX_EVF_REPEAT)) return CZ_ASK_NOTHING;
    switch (ev->key) {
        case KOS_GFX_KEY_ESCAPE: return CZ_ASK_ESCAPE;
        case KOS_GFX_KEY_ENTER: return CZ_ASK_ENTER;
        case 'f': return CZ_ASK_FPS;
        case 'm': return CZ_ASK_MUSIC;
        case '1': c->weapon = 1; break;
        case '2': c->weapon = 2; break;
        case 'q': c->weapon = 3; break;
        default: break;
    }
    return CZ_ASK_NOTHING;
}

void cz_controls_take(cz_controls* c, cz_input* in) {
    const int* k = c->held;
    in->forward = (float)((k[CZ_KEY_W] || k[CZ_KEY_UP]) - (k[CZ_KEY_S] || k[CZ_KEY_DOWN]));
    in->strafe = (float)(k[CZ_KEY_D] - k[CZ_KEY_A]);
    in->turn = (float)(k[CZ_KEY_RIGHT] - k[CZ_KEY_LEFT]);
    in->look = c->look;
    in->fire = k[CZ_KEY_CTRL] || k[CZ_KEY_SPACE] || c->fire;
    in->run = k[CZ_KEY_SHIFT];
    in->weapon = c->weapon;
    c->look = 0.0f;
    c->weapon = 0;
}
