// Ceniza: solid shapes.
//
// The monsters and the weapon are built from a few solid shapes (boxes that
// may taper and lean, bevelled boxes, tubes and cones) placed in frames that
// turn at the joints. Every face finds its own winding (outward from the
// centre of its shape), is left out when it faces away from the eye (gfx3d
// would drop it, after transforming it), and is shaded by its normal:
// lighter facing up and facing the eye, so rounded shapes look round.
#ifndef CZ_SHAPES_H
#define CZ_SHAPES_H

#include "mesh.h"

#define CZ_GLOWS 0x01000000u        // a colour flag: drawn as it is, unlit

typedef struct cz_xf {
    float o[3];
    float x[3], y[3], z[3];         // ahead, up, right
} cz_xf;

// Starts a model: where the eye is, its centre, the light it stands in
void cz_model_begin(cz_mesh* m, float ex, float ey, float ez, float cx, float cy, float cz, cz_rgb light);
cz_xf cz_xf_at(float x, float y, float z, float yaw);
// A frame at local point (px, py, pz) of f, turned by a about one of f's
// axes: 0 its x (roll: y towards z), 1 its y (yaw: x towards z), 2 its z
// (pitch: x towards y, so a positive a lifts what is ahead)
cz_xf cz_turn(const cz_xf* f, float px, float py, float pz, int axis, float a);
// A box centred at (cx, cy, cz) of frame f, half sizes (hx, hy, hz). Its
// top (+y) face is scaled by (tx, tz) and moved ahead by sx: a tapered,
// leaning box; a negative hy turns it upside down (tapered at the bottom)
void cz_mbox(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, float tx, float tz,
             float sx, uint32_t color);
void cz_mcube(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, uint32_t color);
// A box with its edges and corners cut by e: 6 faces, 12 bevels, 8 corners
void cz_mbevel(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, float e, uint32_t color);
// A tube from local point (ax, ay, az) to (bx, by, bz) of frame f, radius
// ra at the first end and rb at the second (0: a cone), n sides (3..8);
// caps: 1 closes the first end, 2 the second
void cz_mtube(const cz_xf* f, float ax, float ay, float az, float bx, float by, float bz, float ra, float rb,
              int n, int caps, uint32_t color);

#endif
