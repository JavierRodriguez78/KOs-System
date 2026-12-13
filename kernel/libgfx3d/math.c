/* Fixed-point maths of libgfx3d: sine and cosine, 4x4 matrices, the
 * perspective projection and the camera (see <kos/gfx3d.h>).
 *
 * Integer only: products are taken in 64 bits and saturated back to kos_fx,
 * 64-bit divisions go through g3d_div64 (programs have no libgcc). */

#include "g3d_internal.h"

/* sin(i * pi / 512) * 65536 rounded, i = 0..256: a quarter wave in steps of
   64 angle units. Linear interpolation between entries is within 1/65536. */
static const int32_t k_sin_quarter[257] = {
    0, 402, 804, 1206, 1608, 2010, 2412, 2814,
    3216, 3617, 4019, 4420, 4821, 5222, 5623, 6023,
    6424, 6824, 7224, 7623, 8022, 8421, 8820, 9218,
    9616, 10014, 10411, 10808, 11204, 11600, 11996, 12391,
    12785, 13180, 13573, 13966, 14359, 14751, 15143, 15534,
    15924, 16314, 16703, 17091, 17479, 17867, 18253, 18639,
    19024, 19409, 19792, 20175, 20557, 20939, 21320, 21699,
    22078, 22457, 22834, 23210, 23586, 23961, 24335, 24708,
    25080, 25451, 25821, 26190, 26558, 26925, 27291, 27656,
    28020, 28383, 28745, 29106, 29466, 29824, 30182, 30538,
    30893, 31248, 31600, 31952, 32303, 32652, 33000, 33347,
    33692, 34037, 34380, 34721, 35062, 35401, 35738, 36075,
    36410, 36744, 37076, 37407, 37736, 38064, 38391, 38716,
    39040, 39362, 39683, 40002, 40320, 40636, 40951, 41264,
    41576, 41886, 42194, 42501, 42806, 43110, 43412, 43713,
    44011, 44308, 44604, 44898, 45190, 45480, 45769, 46056,
    46341, 46624, 46906, 47186, 47464, 47741, 48015, 48288,
    48559, 48828, 49095, 49361, 49624, 49886, 50146, 50404,
    50660, 50914, 51166, 51417, 51665, 51911, 52156, 52398,
    52639, 52878, 53114, 53349, 53581, 53812, 54040, 54267,
    54491, 54714, 54934, 55152, 55368, 55582, 55794, 56004,
    56212, 56418, 56621, 56823, 57022, 57219, 57414, 57607,
    57798, 57986, 58172, 58356, 58538, 58718, 58896, 59071,
    59244, 59415, 59583, 59750, 59914, 60075, 60235, 60392,
    60547, 60700, 60851, 60999, 61145, 61288, 61429, 61568,
    61705, 61839, 61971, 62101, 62228, 62353, 62476, 62596,
    62714, 62830, 62943, 63054, 63162, 63268, 63372, 63473,
    63572, 63668, 63763, 63854, 63944, 64031, 64115, 64197,
    64277, 64354, 64429, 64501, 64571, 64639, 64704, 64766,
    64827, 64884, 64940, 64993, 65043, 65091, 65137, 65180,
    65220, 65259, 65294, 65328, 65358, 65387, 65413, 65436,
    65457, 65476, 65492, 65505, 65516, 65525, 65531, 65535,
    65536,
};

int32_t g3d_sat32(int64_t v) {
    if (v > G3D_I32_MAX) return G3D_I32_MAX;
    if (v < G3D_I32_MIN) return G3D_I32_MIN;
    return (int32_t)v;
}

kos_fx kos_g3d_sin(int32_t angle) {
    const uint32_t a = (uint32_t)angle & 0xFFFFu;           /* one turn */
    const uint32_t quadrant = a >> 14;
    uint32_t q = a & 0x3FFFu;                               /* 0..16383 within the quadrant */
    if (quadrant & 1u) q = 0x4000u - q;                     /* mirror: 1..16384 */
    const uint32_t i = q >> 6, f = q & 63u;
    int32_t v = k_sin_quarter[i];
    if (f) v += ((k_sin_quarter[i + 1] - v) * (int32_t)f + 32) >> 6;
    return (quadrant & 2u) ? -v : v;
}

kos_fx kos_g3d_cos(int32_t angle) {
    return kos_g3d_sin((int32_t)((uint32_t)angle + 0x4000u));
}

void kos_g3d_mat4_identity(kos_g3d_mat4_t* out) {
    if (!out) return;
    for (int i = 0; i < 16; ++i) out->m[i] = (i % 5 == 0) ? KOS_FX_ONE : 0;
}

void kos_g3d_mat4_mul(kos_g3d_mat4_t* out, const kos_g3d_mat4_t* a, const kos_g3d_mat4_t* b) {
    if (!out || !a || !b) return;
    kos_g3d_mat4_t r;
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            int64_t s = 0;
            for (int k = 0; k < 4; ++k) s += (int64_t)a->m[row * 4 + k] * b->m[k * 4 + col];
            r.m[row * 4 + col] = g3d_sat32((s + KOS_FX_HALF) >> KOS_FX_SHIFT);
        }
    *out = r;                                               /* out may alias a or b */
}

void kos_g3d_mat4_translate(kos_g3d_mat4_t* out, kos_fx x, kos_fx y, kos_fx z) {
    if (!out) return;
    kos_g3d_mat4_identity(out);
    out->m[3] = x;
    out->m[7] = y;
    out->m[11] = z;
}

void kos_g3d_mat4_scale(kos_g3d_mat4_t* out, kos_fx x, kos_fx y, kos_fx z) {
    if (!out) return;
    kos_g3d_mat4_identity(out);
    out->m[0] = x;
    out->m[5] = y;
    out->m[10] = z;
}

/* Rotation in the plane of axes (i, j): i turns towards j */
static void rotate(kos_g3d_mat4_t* out, int32_t angle, int i, int j) {
    if (!out) return;
    const kos_fx c = kos_g3d_cos(angle), s = kos_g3d_sin(angle);
    kos_g3d_mat4_identity(out);
    out->m[i * 4 + i] = c;
    out->m[i * 4 + j] = -s;
    out->m[j * 4 + i] = s;
    out->m[j * 4 + j] = c;
}

void kos_g3d_mat4_rotate_x(kos_g3d_mat4_t* out, int32_t angle) { rotate(out, angle, 1, 2); }   /* y -> z */
void kos_g3d_mat4_rotate_y(kos_g3d_mat4_t* out, int32_t angle) { rotate(out, angle, 2, 0); }   /* z -> x */
void kos_g3d_mat4_rotate_z(kos_g3d_mat4_t* out, int32_t angle) { rotate(out, angle, 0, 1); }   /* x -> y */

/* a / b in 16.16, or 0 with *ok cleared when it does not fit */
static kos_fx fx_div(int64_t a, int64_t b, int* ok) {
    if (b == 0) { *ok = 0; return 0; }
    const int64_t q = g3d_div64(a * KOS_FX_ONE, b);
    if (q > G3D_I32_MAX || q < G3D_I32_MIN) { *ok = 0; return 0; }
    return (kos_fx)q;
}

int32_t kos_g3d_mat4_perspective(kos_g3d_mat4_t* out, int32_t fov_y, kos_fx aspect,
                                 kos_fx near_z, kos_fx far_z) {
    if (!out || fov_y < KOS_G3D_DEG(1) || fov_y > KOS_G3D_DEG(179) || aspect <= 0 || near_z <= 0 ||
        far_z <= near_z)
        return KOS_GFX_E_INVALID;
    /* Half the angle, kept in units of 1/131072 turn by interpolating the
       two neighbouring sines when fov_y is odd */
    int64_t s = kos_g3d_sin(fov_y / 2), c = kos_g3d_cos(fov_y / 2);
    if (fov_y & 1) {
        s = (s + kos_g3d_sin(fov_y / 2 + 1)) / 2;
        c = (c + kos_g3d_cos(fov_y / 2 + 1)) / 2;
    }
    int ok = 1;
    const kos_fx f = fx_div(c, s, &ok);                     /* cot(fov_y / 2) */
    const kos_fx fx = ok ? fx_div(f, aspect, &ok) : 0;
    /* Clip z = A * z + B, w = -z: z = 0 on the near plane, z = w on the far */
    const int64_t range = (int64_t)far_z - near_z;
    const kos_fx a = fx_div(-(int64_t)far_z, range, &ok);
    const kos_fx b = fx_div(-(((int64_t)far_z * near_z) >> KOS_FX_SHIFT), range, &ok);
    if (!ok) return KOS_GFX_E_INVALID;
    for (int i = 0; i < 16; ++i) out->m[i] = 0;
    out->m[0] = fx;
    out->m[5] = f;
    out->m[10] = a;
    out->m[11] = b;
    out->m[14] = -KOS_FX_ONE;
    return KOS_GFX_OK;
}

/* Integer square root of v >= 0 */
static uint64_t isqrt64(uint64_t v) {
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

/* Normalise v (any 16.16 values) to unit length in 16.16; 0 if v is zero */
static int normalize(int64_t v[3]) {
    int64_t m = 0;
    for (int i = 0; i < 3; ++i) { const int64_t a = v[i] < 0 ? -v[i] : v[i]; if (a > m) m = a; }
    if (m == 0) return 0;
    int shift = 0;
    while ((m >> shift) >= ((int64_t)1 << 24)) ++shift;      /* keep the squares in 64 bits */
    int64_t s[3], len2 = 0;
    for (int i = 0; i < 3; ++i) { s[i] = v[i] >> shift; len2 += s[i] * s[i]; }
    const int64_t len = (int64_t)isqrt64((uint64_t)len2);
    if (len == 0) return 0;
    for (int i = 0; i < 3; ++i) v[i] = g3d_div64(s[i] * KOS_FX_ONE, len);
    return 1;
}

static void cross(int64_t out[3], const int64_t a[3], const int64_t b[3]) {
    out[0] = (a[1] * b[2] - a[2] * b[1]) >> KOS_FX_SHIFT;
    out[1] = (a[2] * b[0] - a[0] * b[2]) >> KOS_FX_SHIFT;
    out[2] = (a[0] * b[1] - a[1] * b[0]) >> KOS_FX_SHIFT;
}

void kos_g3d_mat4_look_at(kos_g3d_mat4_t* out, const kos_g3d_vec3_t* eye,
                          const kos_g3d_vec3_t* target, const kos_g3d_vec3_t* up) {
    if (!out) return;
    kos_g3d_mat4_identity(out);
    if (!eye || !target || !up) return;
    int64_t f[3] = { (int64_t)target->x - eye->x, (int64_t)target->y - eye->y, (int64_t)target->z - eye->z };
    int64_t u0[3] = { up->x, up->y, up->z }, s[3], u[3];
    if (!normalize(f) || !normalize(u0)) return;            /* eye == target or no up: identity */
    cross(s, f, u0);
    if (!normalize(s)) return;                              /* up parallel to the view direction */
    cross(u, s, f);
    const int64_t e[3] = { eye->x, eye->y, eye->z };
    const int64_t* rows[3] = { s, u, f };
    for (int r = 0; r < 3; ++r) {
        const int sign = r == 2 ? -1 : 1;                   /* the camera looks down -Z */
        int64_t t = 0;
        for (int i = 0; i < 3; ++i) {
            out->m[r * 4 + i] = (kos_fx)(sign * rows[r][i]);
            t += sign * rows[r][i] * e[i];
        }
        out->m[r * 4 + 3] = g3d_sat32(-((t + KOS_FX_HALF) >> KOS_FX_SHIFT));
    }
}
