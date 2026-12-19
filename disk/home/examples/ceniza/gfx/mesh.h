// Ceniza: what the frame is made of: meshes of quads, and boxes.
#ifndef CZ_MESH_H
#define CZ_MESH_H

#include <kos/gfx3d.h>
#include "light.h"

// Four vertices a quad, up to cap of them
typedef struct cz_mesh {
    kos_g3d_vertex_t* v;
    int quads, cap;
} cz_mesh;

static inline kos_fx cz_fx(float f) { return cz_round(f * 65536.0f); }

// The next quad's vertices, or 0 when the mesh is full
kos_g3d_vertex_t* cz_quad(cz_mesh* m);
void cz_set(kos_g3d_vertex_t* v, float x, float y, float z, kos_fx u, kos_fx t, uint32_t c);

uint32_t cz_mix(uint32_t a, uint32_t b, int k);        // k/256 of b, the rest of a
uint32_t cz_scale_color(uint32_t c, int k);             // k/256 of c

// The light a box is drawn in, with fog (1.0: its colour as given); a
// negative r: the box glows, its colour as it is
static const cz_rgb CZ_GLOW = { -1.0f, -1.0f, -1.0f };

// Corner i of a box: bit 0 +x, bit 1 +y, bit 2 +z. Each face lists its corners
// counter-clockwise as seen from outside
extern const uint8_t k_faces[6][4];

// A box of half sizes (hx, hy, hz) centred at (x, y, z), turned by yaw about
// the vertical axis (local +x becomes (cos yaw, sin yaw)), in a light
void cz_box(cz_mesh* m, float x, float y, float z, float hx, float hy, float hz, float yaw,
            uint32_t color, cz_rgb light);

#endif
