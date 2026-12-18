/*
 * kcc runtime: the C library of every program compiled by kcc. kcc embeds
 * this file and compiles it ahead of the program, so it may only use what
 * kcc supports. A program may define a function with the same name as one
 * here: its own definition is used instead.
 *
 * #include <stdio.h>, <stdlib.h>, <string.h>, <ctype.h>, ... are accepted
 * and ignored: everything below is always available.
 */

typedef unsigned int size_t;
typedef int ssize_t;
typedef int ptrdiff_t;
typedef int intptr_t;
typedef unsigned int uintptr_t;
typedef signed char int8_t;
typedef unsigned char uint8_t;
typedef short int16_t;
typedef unsigned short uint16_t;
typedef int int32_t;
typedef unsigned int uint32_t;
typedef int time_t;
typedef int clock_t;
typedef char* va_list;

#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, type) __builtin_va_arg(ap, type)
#define va_end(ap) __builtin_va_end(ap)
#define va_copy(d, s) ((d) = (s))

#define NULL ((void*)0)
#define EOF (-1)
#define bool _Bool
#define true 1
#define false 0
#define RAND_MAX 32767
#define CHAR_BIT 8
#define SCHAR_MIN (-128)
#define SCHAR_MAX 127
#define CHAR_MIN (-128)
#define CHAR_MAX 127
#define UCHAR_MAX 255
#define SHRT_MIN (-32768)
#define SHRT_MAX 32767
#define USHRT_MAX 65535
#define INT_MIN (-2147483647 - 1)
#define INT_MAX 2147483647
#define UINT_MAX 4294967295u
#define LONG_MIN (-2147483647 - 1)
#define LONG_MAX 2147483647
#define ULONG_MAX 4294967295u
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define CLOCKS_PER_SEC 1000
#define BUFSIZ 512
#define offsetof(type, member) ((size_t)&((type*)0)->member)
#define assert(e) ((e) ? (void)0 : __kcc_assert_fail(#e, __FILE__, __LINE__))

/* Colors for set_color() (VGA palette) */
#define BLACK 0
#define BLUE 1
#define GREEN 2
#define CYAN 3
#define RED 4
#define MAGENTA 5
#define BROWN 6
#define LIGHTGRAY 7
#define DARKGRAY 8
#define LIGHTBLUE 9
#define LIGHTGREEN 10
#define LIGHTCYAN 11
#define LIGHTRED 12
#define LIGHTMAGENTA 13
#define YELLOW 14
#define WHITE 15

/* Keys returned by getch() besides characters */
#define KEY_ESC 27
#define KEY_ENTER 10
#define KEY_BACKSPACE 8
#define KEY_F1 0xE1
#define KEY_F2 0xE2
#define KEY_F3 0xE3
#define KEY_F4 0xE4
#define KEY_F5 0xE5
#define KEY_F6 0xE6
#define KEY_F7 0xE7
#define KEY_F8 0xE8
#define KEY_F9 0xE9
#define KEY_F10 0xEA
#define KEY_PGUP 0xF1
#define KEY_PGDN 0xF2
#define KEY_UP 0xF3
#define KEY_DOWN 0xF4
#define KEY_LEFT 0xF5
#define KEY_RIGHT 0xF6

/* ---- Graphics: <kos/gfx.h> (windows) and <kos/gfx3d.h> (3D renderer) ----
   The same types, constants and functions as the headers used by programs
   built with gcc (kernel/include/kos/gfx.h, gfx3d.h); see kernel/docs. The
   3D renderer itself is the copy built into the kernel. kcc has no floating
   point, so KOS_FX(0.5) is not available: use KOS_FX_RATIO(1, 2). */
typedef uint32_t kos_gfx_window_t;
#define KOS_GFX_ABI_VERSION 1
#define KOS_GFX_NO_WINDOW 0
#define KOS_GFX_OK 0
#define KOS_GFX_E_INVALID (-1)
#define KOS_GFX_E_UNAVAILABLE (-2)
#define KOS_GFX_E_NO_MEMORY (-3)
#define KOS_GFX_E_LIMIT (-4)
#define KOS_GFX_E_HANDLE (-5)
#define KOS_GFX_E_UNSUPPORTED (-6)
#define KOS_GFX_E_DEVICE_LOST (-7)
#define KOS_GFX_MAX_WIDTH 1024
#define KOS_GFX_MAX_HEIGHT 768
#define KOS_GFX_MAX_WINDOWS 4
#define KOS_GFX_TITLE_MAX 48
#define KOS_GFX_FORMAT_XRGB8888 1
#define KOS_GFX_RGB(r, g, b) ((((uint32_t)(r) & 255) << 16) | (((uint32_t)(g) & 255) << 8) | ((uint32_t)(b) & 255))
typedef struct kos_gfx_window_desc {
    uint32_t struct_size, abi_version, width, height, format, flags;
    char title[48];
} kos_gfx_window_desc_t;
typedef struct kos_gfx_surface {
    uint32_t struct_size, format, width, height, stride, length;
    const void* pixels;
} kos_gfx_surface_t;
#define KOS_GFX_EVENT_NONE 0
#define KOS_GFX_EVENT_KEY_DOWN 1
#define KOS_GFX_EVENT_KEY_UP 2
#define KOS_GFX_EVENT_FOCUS_IN 3
#define KOS_GFX_EVENT_FOCUS_OUT 4
#define KOS_GFX_EVENT_CLOSE 5
#define KOS_GFX_EVENT_OVERFLOW 6
#define KOS_GFX_EVF_REPEAT 1
#define KOS_GFX_MOD_SHIFT 1
#define KOS_GFX_MOD_CTRL 2
#define KOS_GFX_MOD_ALT 4
#define KOS_GFX_KEY_ESCAPE 0x1B
#define KOS_GFX_KEY_ENTER 0x0D
#define KOS_GFX_KEY_BACKSPACE 0x08
#define KOS_GFX_KEY_TAB 0x09
#define KOS_GFX_KEY_SPACE 0x20
#define KOS_GFX_KEY_UP 0x100
#define KOS_GFX_KEY_DOWN 0x101
#define KOS_GFX_KEY_LEFT 0x102
#define KOS_GFX_KEY_RIGHT 0x103
typedef struct kos_gfx_event {
    uint32_t type, window, key, text, modifiers, flags, count, time_ms;
} kos_gfx_event_t;

typedef int32_t kos_fx;
#define KOS_FX_SHIFT 16
#define KOS_FX_ONE 65536
#define KOS_FX_HALF 32768
#define KOS_FX_INT(i) ((kos_fx)((int32_t)(i) * 65536))
#define KOS_FX_RATIO(n, d) ((kos_fx)(((int32_t)(n) * 65536) / (int32_t)(d)))
#define KOS_G3D_TURN 65536
#define KOS_G3D_DEG(d) ((int32_t)((int32_t)(d) * 65536 / 360))
#define KOS_G3D_MAX_SIZE 1024
#define KOS_G3D_MAX_TEXTURE 1024
#define KOS_G3D_MAX_VERTICES 65535
typedef struct kos_g3d_vec3 { kos_fx x, y, z; } kos_g3d_vec3_t;
typedef struct kos_g3d_mat4 { kos_fx m[16]; } kos_g3d_mat4_t;
typedef struct kos_g3d_vertex { kos_fx x, y, z, u, v; uint32_t color; } kos_g3d_vertex_t;
typedef struct kos_g3d_texture { const uint32_t* pixels; uint32_t width, height, stride; } kos_g3d_texture_t;
typedef struct kos_g3d_target { uint32_t* pixels; uint32_t width, height, stride; } kos_g3d_target_t;
#define KOS_G3D_DEPTH_BYTES(w, h) ((uint32_t)(w) * (uint32_t)(h) * 4)
#define KOS_G3D_CULL_NONE 0
#define KOS_G3D_CULL_BACK 1
#define KOS_G3D_CULL_FRONT 2
#define KOS_G3D_CLEAR_COLOR 1
#define KOS_G3D_CLEAR_DEPTH 2
typedef struct kos_g3d_context {
    uint32_t magic;
    kos_g3d_target_t target;
    uint32_t* depth;
    uint32_t cull;
    const kos_g3d_texture_t* texture;
    kos_g3d_mat4_t model, view, projection, mvp;
    uint32_t mvp_dirty, stats_triangles, stats_pixels;
    uint32_t reserved[5];
} kos_g3d_context_t;
/* Backends (<kos/gfx3d.h> version 2, kernel/docs/gfx3d.md#backends) */
#define KOS_G3D_MODE_AUTO 0
#define KOS_G3D_MODE_SOFTWARE 1
#define KOS_G3D_MODE_HARDWARE 2
#define KOS_G3D_BACKEND_NONE 0
#define KOS_G3D_BACKEND_CPU 1
#define KOS_G3D_BACKEND_DEVICE 2
#define KOS_G3D_REASON_NONE 0
#define KOS_G3D_REASON_DEVICE_READY 1
#define KOS_G3D_REASON_SOFTWARE_MODE 2
#define KOS_G3D_REASON_NO_DEVICE 3
#define KOS_G3D_REASON_NOT_STARTED 4
#define KOS_G3D_REASON_DISPLAY_ONLY 5
#define KOS_G3D_REASON_MISSING_CAPS 6
#define KOS_G3D_REASON_TARGET_TOO_LARGE 7
#define KOS_G3D_REASON_OPEN_FAILED 8
#define KOS_G3D_REASON_DEVICE_LOST 9
#define KOS_G3D_REASON_INTERFACE 10
#define KOS_G3D_CAP_TRIANGLES 1
#define KOS_G3D_CAP_DEPTH 2
#define KOS_G3D_CAP_TEXTURES 4
#define KOS_G3D_CAP_CULL 8
#define KOS_G3D_CAPS_REQUIRED 15
#define KOS_G3D_CAP_MODULATE 64
#define KOS_G3D_TEXTURE_REPLACE 0
#define KOS_G3D_TEXTURE_MODULATE 1
typedef struct kos_g3d_options { uint32_t struct_size, mode, flags; } kos_g3d_options_t;
typedef struct kos_g3d_backend_info {
    uint32_t struct_size, backend, mode, reason, device_caps;
    char device_name[32];
} kos_g3d_backend_info_t;

/* ---- The system: KOs' API table (0x7F000) and kernel table (0x100000) ---- */
struct __kos_api {
    void (*putc)(char c);
    void (*puts)(const char* s);
    void (*hex)(unsigned char v);
    void (*listroot)(void);
    void (*listdir)(const char* path);
    void (*listdir_ex)(const char* path, unsigned flags);
    void (*clear)(void);
    void (*set_attr)(unsigned char attr);
    void (*set_color)(unsigned char fg, unsigned char bg);
    int (*get_argc)(void);
    const char* (*get_arg)(int index);
    const char* cmdline;
    int (*mkdir)(const char* path, int parents);
    int (*chdir)(const char* path);
    const char* cwd;
    unsigned (*total_frames)(void);
    unsigned (*free_frames)(void);
    unsigned (*heap_size)(void);
    unsigned (*heap_used)(void);
    unsigned (*pci_cfg_read)(unsigned char b, unsigned char d, unsigned char f, unsigned char o);
    int (*readfile)(const char* path, char* buf, unsigned max);
    int (*exec)(const char* path, int argc, const char** argv, const char* cmdline);
    int (*process_info)(char* buf, int max);
    int (*key_poll)(char* out);
    void (*get_datetime)(unsigned short* y, unsigned char* mo, unsigned char* d,
                         unsigned char* h, unsigned char* mi, unsigned char* s);
    int (*battery)(void);
    int (*rename)(const char* from, const char* to);
    int (*sockets)(void* out, int max, int tcp, int udp, int listening);
    int (*enumdir)(const char* path, void* callback, void* userdata);
    int (*writefile)(const char* path, const char* data, unsigned len, int append);
    int (*remove)(const char* path);
    int (*run)(const char* cmdline, char* out, unsigned out_size, int* exit_code);
};
struct __kos_sys {
    void* __r0[8];
    unsigned (*uptime_ms)(void);
    void* __r9[7];
    void (*sleep_ms)(unsigned ms);
    void* __r17[2];
    int (*cpu_count)(void);
    void* __r20;
    unsigned (*thread_create)(void (*fn)(void*), void* arg, int cpu);
    int (*thread_join)(unsigned tid);
    int32_t (*gfx_open)(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out);
    int32_t (*gfx_present)(kos_gfx_window_t window, const kos_gfx_surface_t* surface);
    int32_t (*gfx_next_event)(kos_gfx_window_t window, kos_gfx_event_t* out, uint32_t timeout_ms);
    int32_t (*gfx_close)(kos_gfx_window_t window);
    int32_t (*g3d_init)(kos_g3d_context_t* ctx, const kos_g3d_target_t* target, uint32_t* depth, uint32_t depth_bytes);
    void (*g3d_destroy)(kos_g3d_context_t* ctx);
    int32_t (*g3d_clear)(kos_g3d_context_t* ctx, uint32_t flags, uint32_t color);
    int32_t (*g3d_set_model)(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);
    int32_t (*g3d_set_view)(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);
    int32_t (*g3d_set_projection)(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);
    int32_t (*g3d_set_cull)(kos_g3d_context_t* ctx, uint32_t mode);
    int32_t (*g3d_set_texture)(kos_g3d_context_t* ctx, const kos_g3d_texture_t* tex);
    int32_t (*g3d_draw_triangles)(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t count);
    int32_t (*g3d_draw_indexed)(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t vertex_count,
                                const uint16_t* indices, uint32_t index_count);
    int32_t (*g3d_surface)(const kos_g3d_context_t* ctx, kos_gfx_surface_t* out);
    void (*g3d_mat4_identity)(kos_g3d_mat4_t* out);
    void (*g3d_mat4_mul)(kos_g3d_mat4_t* out, const kos_g3d_mat4_t* a, const kos_g3d_mat4_t* b);
    void (*g3d_mat4_translate)(kos_g3d_mat4_t* out, kos_fx x, kos_fx y, kos_fx z);
    void (*g3d_mat4_scale)(kos_g3d_mat4_t* out, kos_fx x, kos_fx y, kos_fx z);
    void (*g3d_mat4_rotate_x)(kos_g3d_mat4_t* out, int32_t angle);
    void (*g3d_mat4_rotate_y)(kos_g3d_mat4_t* out, int32_t angle);
    void (*g3d_mat4_rotate_z)(kos_g3d_mat4_t* out, int32_t angle);
    int32_t (*g3d_mat4_perspective)(kos_g3d_mat4_t* out, int32_t fov_y, kos_fx aspect, kos_fx near_z, kos_fx far_z);
    void (*g3d_mat4_look_at)(kos_g3d_mat4_t* out, const kos_g3d_vec3_t* eye, const kos_g3d_vec3_t* target,
                             const kos_g3d_vec3_t* up);
    kos_fx (*g3d_sin)(int32_t angle);
    kos_fx (*g3d_cos)(int32_t angle);
    void* __audio[14];               /* <kos/audio.h>: not offered to kcc programs */
    int32_t (*g3d_init_ex)(kos_g3d_context_t* ctx, const kos_g3d_target_t* target, uint32_t* depth,
                           uint32_t depth_bytes, const kos_g3d_options_t* options, kos_g3d_backend_info_t* info);
    int32_t (*g3d_backend_info)(const kos_g3d_context_t* ctx, kos_g3d_backend_info_t* info);
    const char* (*g3d_reason_text)(uint32_t reason);
    void* __r5[5];
    int32_t (*g3d_present)(kos_g3d_context_t* ctx, kos_gfx_window_t window);
    int32_t (*g3d_set_texture_mode)(kos_g3d_context_t* ctx, uint32_t mode);
};
#define __API ((struct __kos_api*)0x7F000)
#define __SYS ((struct __kos_sys*)0x100000)

int main();
void exit(int code);

/* ---- Graphics functions (see the types above) ---- */
int32_t kos_gfx_open(const kos_gfx_window_desc_t* d, kos_gfx_window_t* out) { return __SYS->gfx_open(d, out); }
int32_t kos_gfx_present(kos_gfx_window_t w, const kos_gfx_surface_t* s) { return __SYS->gfx_present(w, s); }
int32_t kos_gfx_next_event(kos_gfx_window_t w, kos_gfx_event_t* e, uint32_t ms) { return __SYS->gfx_next_event(w, e, ms); }
int32_t kos_gfx_close(kos_gfx_window_t w) { return __SYS->gfx_close(w); }
int32_t kos_g3d_init(kos_g3d_context_t* c, const kos_g3d_target_t* t, uint32_t* depth, uint32_t bytes) { return __SYS->g3d_init(c, t, depth, bytes); }
void kos_g3d_destroy(kos_g3d_context_t* c) { __SYS->g3d_destroy(c); }
int32_t kos_g3d_clear(kos_g3d_context_t* c, uint32_t flags, uint32_t color) { return __SYS->g3d_clear(c, flags, color); }
int32_t kos_g3d_set_model(kos_g3d_context_t* c, const kos_g3d_mat4_t* m) { return __SYS->g3d_set_model(c, m); }
int32_t kos_g3d_set_view(kos_g3d_context_t* c, const kos_g3d_mat4_t* m) { return __SYS->g3d_set_view(c, m); }
int32_t kos_g3d_set_projection(kos_g3d_context_t* c, const kos_g3d_mat4_t* m) { return __SYS->g3d_set_projection(c, m); }
int32_t kos_g3d_set_cull(kos_g3d_context_t* c, uint32_t mode) { return __SYS->g3d_set_cull(c, mode); }
int32_t kos_g3d_set_texture(kos_g3d_context_t* c, const kos_g3d_texture_t* t) { return __SYS->g3d_set_texture(c, t); }
int32_t kos_g3d_draw_triangles(kos_g3d_context_t* c, const kos_g3d_vertex_t* v, uint32_t n) { return __SYS->g3d_draw_triangles(c, v, n); }
int32_t kos_g3d_draw_indexed(kos_g3d_context_t* c, const kos_g3d_vertex_t* v, uint32_t nv, const uint16_t* idx, uint32_t ni) {
    return __SYS->g3d_draw_indexed(c, v, nv, idx, ni);
}
int32_t kos_g3d_surface(const kos_g3d_context_t* c, kos_gfx_surface_t* out) { return __SYS->g3d_surface(c, out); }
void kos_g3d_mat4_identity(kos_g3d_mat4_t* o) { __SYS->g3d_mat4_identity(o); }
void kos_g3d_mat4_mul(kos_g3d_mat4_t* o, const kos_g3d_mat4_t* a, const kos_g3d_mat4_t* b) { __SYS->g3d_mat4_mul(o, a, b); }
void kos_g3d_mat4_translate(kos_g3d_mat4_t* o, kos_fx x, kos_fx y, kos_fx z) { __SYS->g3d_mat4_translate(o, x, y, z); }
void kos_g3d_mat4_scale(kos_g3d_mat4_t* o, kos_fx x, kos_fx y, kos_fx z) { __SYS->g3d_mat4_scale(o, x, y, z); }
void kos_g3d_mat4_rotate_x(kos_g3d_mat4_t* o, int32_t a) { __SYS->g3d_mat4_rotate_x(o, a); }
void kos_g3d_mat4_rotate_y(kos_g3d_mat4_t* o, int32_t a) { __SYS->g3d_mat4_rotate_y(o, a); }
void kos_g3d_mat4_rotate_z(kos_g3d_mat4_t* o, int32_t a) { __SYS->g3d_mat4_rotate_z(o, a); }
int32_t kos_g3d_mat4_perspective(kos_g3d_mat4_t* o, int32_t fov, kos_fx aspect, kos_fx n, kos_fx f) {
    return __SYS->g3d_mat4_perspective(o, fov, aspect, n, f);
}
void kos_g3d_mat4_look_at(kos_g3d_mat4_t* o, const kos_g3d_vec3_t* e, const kos_g3d_vec3_t* t, const kos_g3d_vec3_t* u) {
    __SYS->g3d_mat4_look_at(o, e, t, u);
}
kos_fx kos_g3d_sin(int32_t a) { return __SYS->g3d_sin(a); }
kos_fx kos_g3d_cos(int32_t a) { return __SYS->g3d_cos(a); }
int32_t kos_g3d_init_ex(kos_g3d_context_t* c, const kos_g3d_target_t* t, uint32_t* depth, uint32_t bytes,
                        const kos_g3d_options_t* o, kos_g3d_backend_info_t* i) {
    return __SYS->g3d_init_ex(c, t, depth, bytes, o, i);
}
int32_t kos_g3d_backend_info(const kos_g3d_context_t* c, kos_g3d_backend_info_t* i) { return __SYS->g3d_backend_info(c, i); }
const char* kos_g3d_reason_text(uint32_t r) { return __SYS->g3d_reason_text(r); }
int32_t kos_g3d_present(kos_g3d_context_t* c, kos_gfx_window_t w) { return __SYS->g3d_present(c, w); }
int32_t kos_g3d_set_texture_mode(kos_g3d_context_t* c, uint32_t m) { return __SYS->g3d_set_texture_mode(c, m); }

/* ---- strings and memory ---- */
size_t strlen(const char* s) { const char* p = s; while (*p) ++p; return p - s; }
char* strcpy(char* d, const char* s) { char* r = d; while ((*d++ = *s++)) ; return r; }
char* strncpy(char* d, const char* s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; ++i) d[i] = s[i];
    for (; i < n; ++i) d[i] = 0;
    return d;
}
char* strcat(char* d, const char* s) { strcpy(d + strlen(d), s); return d; }
char* strncat(char* d, const char* s, size_t n) {
    char* p = d + strlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = 0;
    return d;
}
int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char* a, const char* b, size_t n) {
    for (; n; --n, ++a, ++b) {
        if (*a != *b || !*a) return (unsigned char)*a - (unsigned char)*b;
    }
    return 0;
}
char* strchr(const char* s, int c) {
    for (;; ++s) { if (*s == (char)c) return (char*)s; if (!*s) return NULL; }
}
char* strrchr(const char* s, int c) {
    const char* r = NULL;
    for (;; ++s) { if (*s == (char)c) r = s; if (!*s) return (char*)r; }
}
char* strstr(const char* h, const char* n) {
    size_t nl = strlen(n);
    if (!nl) return (char*)h;
    for (; *h; ++h) if (*h == *n && strncmp(h, n, nl) == 0) return (char*)h;
    return NULL;
}
void* memcpy(void* d, const void* s, size_t n) {
    char* a = d; const char* b = s;
    while (n--) *a++ = *b++;
    return d;
}
void* memmove(void* d, const void* s, size_t n) {
    char* a = d; const char* b = s;
    if (a < b) while (n--) *a++ = *b++;
    else { a += n; b += n; while (n--) *--a = *--b; }
    return d;
}
void* memset(void* d, int c, size_t n) { char* a = d; while (n--) *a++ = (char)c; return d; }
int memcmp(const void* x, const void* y, size_t n) {
    const unsigned char* a = x; const unsigned char* b = y;
    for (; n; --n, ++a, ++b) if (*a != *b) return *a - *b;
    return 0;
}
void* memchr(const void* s, int c, size_t n) {
    const unsigned char* p = s;
    for (; n; --n, ++p) if (*p == (unsigned char)c) return (void*)p;
    return NULL;
}

/* ---- character classes ---- */
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isspace(int c) { return c == ' ' || (c >= 9 && c <= 13); }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isprint(int c) { return c >= 32 && c < 127; }
int ispunct(int c) { return isprint(c) && !isalnum(c) && c != ' '; }
int iscntrl(int c) { return (c >= 0 && c < 32) || c == 127; }
int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }

/* ---- memory allocation: first fit over a 2 MiB heap ---- */
#define __KCC_HEAP (2 * 1024 * 1024)
struct __kcc_blk { unsigned size; unsigned free; struct __kcc_blk* next; unsigned pad; };
static char __kcc_heap[__KCC_HEAP];
static struct __kcc_blk* __kcc_first;
static struct __kcc_blk* __kcc_last;
static unsigned __kcc_top;

void* malloc(size_t n) {
    struct __kcc_blk* b;
    if (n == 0) n = 1;
    n = (n + 15) & ~15u;
    for (b = __kcc_first; b; b = b->next) {
        if (b->free && b->size >= n) {
            if (b->size >= n + 48) {
                struct __kcc_blk* r = (struct __kcc_blk*)((char*)(b + 1) + n);
                r->size = b->size - n - 16; r->free = 1; r->next = b->next;
                if (__kcc_last == b) __kcc_last = r;
                b->next = r; b->size = n;
            }
            b->free = 0;
            return b + 1;
        }
    }
    if (__kcc_top + 16 + n > __KCC_HEAP) return NULL;
    b = (struct __kcc_blk*)(__kcc_heap + __kcc_top);
    __kcc_top += 16 + n;
    b->size = n; b->free = 0; b->next = NULL;
    if (__kcc_last) __kcc_last->next = b; else __kcc_first = b;
    __kcc_last = b;
    return b + 1;
}
void free(void* p) {
    struct __kcc_blk* b;
    if (!p) return;
    b = (struct __kcc_blk*)p - 1;
    b->free = 1;
    while (b->next && b->next->free) {
        if (__kcc_last == b->next) __kcc_last = b;
        b->size += 16 + b->next->size;
        b->next = b->next->next;
    }
}
void* calloc(size_t n, size_t size) {
    void* p = malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
void* realloc(void* p, size_t n) {
    struct __kcc_blk* b;
    void* q;
    if (!p) return malloc(n);
    b = (struct __kcc_blk*)p - 1;
    if (b->size >= n) return p;
    q = malloc(n);
    if (!q) return NULL;
    memcpy(q, p, b->size);
    free(p);
    return q;
}
char* strdup(const char* s) {
    char* d = malloc(strlen(s) + 1);
    if (d) strcpy(d, s);
    return d;
}

/* ---- numbers ---- */
int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long strtol(const char* s, char** end, int base) {
    unsigned long v = 0;
    int neg = 0, any = 0, d;
    while (isspace(*s)) ++s;
    if (*s == '-') { neg = 1; ++s; } else if (*s == '+') ++s;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    else if (base == 0 && s[0] == '0') base = 8;
    else if (base == 0) base = 10;
    for (;; ++s) {
        if (isdigit(*s)) d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d; any = 1;
    }
    if (end) *end = (char*)s;
    (void)any;
    return neg ? -(long)v : (long)v;
}
unsigned long strtoul(const char* s, char** end, int base) { return (unsigned long)strtol(s, end, base); }
int atoi(const char* s) { return (int)strtol(s, NULL, 10); }
long atol(const char* s) { return strtol(s, NULL, 10); }

static unsigned __kcc_seed = 1;
int rand(void) { __kcc_seed = __kcc_seed * 1103515245u + 12345u; return (__kcc_seed >> 16) & 0x7FFF; }
void srand(unsigned s) { __kcc_seed = s; }

static void __kcc_swap(char* a, char* b, size_t n) { while (n--) { char t = *a; *a++ = *b; *b++ = t; } }
void qsort(void* base, size_t n, size_t size, int (*cmp)(const void*, const void*)) {
    /* shell sort: no recursion, fine for the sizes programs use here */
    char* a = base;
    size_t gap, i, j;
    for (gap = n / 2; gap > 0; gap /= 2)
        for (i = gap; i < n; ++i)
            for (j = i; j >= gap && cmp(a + (j - gap) * size, a + j * size) > 0; j -= gap)
                __kcc_swap(a + (j - gap) * size, a + j * size, size);
}
void* bsearch(const void* key, const void* base, size_t n, size_t size, int (*cmp)(const void*, const void*)) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        const char* p = (const char*)base + mid * size;
        int c = cmp(key, p);
        if (c == 0) return (void*)p;
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

/* ---- time ---- */
unsigned uptime_ms(void) { return __SYS->uptime_ms(); }
clock_t clock(void) { return (clock_t)__SYS->uptime_ms(); }
void sleep_ms(unsigned ms) { __SYS->sleep_ms(ms); }
unsigned sleep(unsigned s) { __SYS->sleep_ms(s * 1000); return 0; }
int usleep(unsigned us) { __SYS->sleep_ms((us + 999) / 1000); return 0; }
time_t time(time_t* t) {
    unsigned short y; unsigned char mo, d, h, mi, s;
    int days, i;
    static int mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    __API->get_datetime(&y, &mo, &d, &h, &mi, &s);
    days = 0;
    for (i = 1970; i < y; ++i) days += (i % 4 == 0 && (i % 100 != 0 || i % 400 == 0)) ? 366 : 365;
    for (i = 1; i < mo; ++i) days += mdays[i - 1] + (i == 2 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
    days += d - 1;
    {
        time_t r = ((days * 24 + h) * 60 + mi) * 60 + s;
        if (t) *t = r;
        return r;
    }
}
void get_datetime(int* year, int* month, int* day, int* hour, int* min, int* sec) {
    unsigned short y; unsigned char mo, d, h, mi, s;
    __API->get_datetime(&y, &mo, &d, &h, &mi, &s);
    if (year) *year = y; if (month) *month = mo; if (day) *day = d;
    if (hour) *hour = h; if (min) *min = mi; if (sec) *sec = s;
}

/* ---- keyboard ---- */
static int __kcc_pending = -1;
int kbhit(void) {
    char c;
    if (__kcc_pending < 0 && __API->key_poll(&c)) __kcc_pending = (unsigned char)c;
    return __kcc_pending >= 0;
}
int getch(void) {
    char c;
    int k;
    if (__kcc_pending >= 0) { k = __kcc_pending; __kcc_pending = -1; return k; }
    while (!__API->key_poll(&c)) __SYS->sleep_ms(10);
    k = (unsigned char)c;
    if (k == '\r') k = '\n';
    return k;
}

/* ---- console output ---- */
static char __kcc_obuf[256];
static int __kcc_olen;
static void __kcc_con_flush(void) {
    if (__kcc_olen) { __kcc_obuf[__kcc_olen] = 0; __API->puts(__kcc_obuf); __kcc_olen = 0; }
}
static void __kcc_con_put(int c) {
    if (c == 0) return;
    __kcc_obuf[__kcc_olen++] = (char)c;
    if (__kcc_olen >= 255) __kcc_con_flush();
}
void clear_screen(void) { __kcc_con_flush(); __API->clear(); }
void clrscr(void) { clear_screen(); }
void set_color(int fg, int bg) { __kcc_con_flush(); __API->set_color(fg, bg); }

/* ---- FILE ---- */
#define __KCC_CON_OUT 1
#define __KCC_CON_IN 2
#define __KCC_READ 3
#define __KCC_WRITE 4
typedef struct __kcc_file {
    int kind;
    char* buf;
    int len, cap, pos;
    int eof, err, append;
    char path[160];
} FILE;
FILE __kcc_stdin = {__KCC_CON_IN};
FILE __kcc_stdout = {__KCC_CON_OUT};
FILE __kcc_stderr = {__KCC_CON_OUT};
#define stdin (&__kcc_stdin)
#define stdout (&__kcc_stdout)
#define stderr (&__kcc_stderr)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
static FILE* __kcc_open[16];

/* line input with echo and backspace, like a terminal */
static char __kcc_line[512];
static int __kcc_linelen, __kcc_linepos;
static int __kcc_unget = -1;
static void __kcc_read_line(void) {
    int n = 0, c;
    __kcc_con_flush();
    for (;;) {
        c = getch();
        if (c == 3) { __API->puts("^C\n"); exit(130); }
        if (c == 4 && n == 0) { __kcc_linelen = 0; __kcc_linepos = 0; __kcc_stdin.eof = 1; return; }
        if (c == 8 || c == 127) { if (n > 0) { --n; __API->puts("\b \b"); } continue; }
        if (c == '\n') { __API->putc('\n'); __kcc_line[n++] = '\n'; break; }
        if (c >= 32 && c < 127 && n < 510) { __kcc_line[n++] = (char)c; __API->putc((char)c); }
    }
    __kcc_linelen = n; __kcc_linepos = 0;
}
int getchar(void) {
    int c;
    if (__kcc_unget >= 0) { c = __kcc_unget; __kcc_unget = -1; return c; }
    if (__kcc_linepos >= __kcc_linelen) {
        __kcc_read_line();
        if (__kcc_linelen == 0) return EOF;
    }
    return (unsigned char)__kcc_line[__kcc_linepos++];
}

static int __kcc_grow(FILE* f, int need) {
    char* nb;
    int cap;
    if (f->len + need <= f->cap) return 1;
    cap = f->cap ? f->cap * 2 : 1024;
    while (cap < f->len + need) cap *= 2;
    nb = realloc(f->buf, cap);
    if (!nb) { f->err = 1; return 0; }
    f->buf = nb; f->cap = cap;
    return 1;
}
int fputc(int c, FILE* f) {
    if (f->kind == __KCC_CON_OUT) { __kcc_con_put(c); if (c == '\n') __kcc_con_flush(); return (unsigned char)c; }
    if (f->kind != __KCC_WRITE || !__kcc_grow(f, 1)) return EOF;
    f->buf[f->len++] = (char)c;
    return (unsigned char)c;
}
int putc(int c, FILE* f) { return fputc(c, f); }
int putchar(int c) { return fputc(c, stdout); }
int fputs(const char* s, FILE* f) { while (*s) if (fputc(*s++, f) == EOF) return EOF; return 0; }
int puts(const char* s) { fputs(s, stdout); fputc('\n', stdout); return 0; }
int fgetc(FILE* f) {
    if (f->kind == __KCC_CON_IN) { int c = getchar(); if (c == EOF) f->eof = 1; return c; }
    if (f->kind != __KCC_READ) return EOF;
    if (f->pos >= f->len) { f->eof = 1; return EOF; }
    return (unsigned char)f->buf[f->pos++];
}
int getc(FILE* f) { return fgetc(f); }
int ungetc(int c, FILE* f) {
    if (c == EOF) return EOF;
    if (f->kind == __KCC_CON_IN) { __kcc_unget = c; return c; }
    if (f->kind == __KCC_READ && f->pos > 0) { f->buf[--f->pos] = (char)c; f->eof = 0; return c; }
    return EOF;
}
char* fgets(char* s, int n, FILE* f) {
    int i = 0, c;
    if (n <= 0) return NULL;
    while (i < n - 1) {
        c = fgetc(f);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return NULL;
    s[i] = 0;
    return s;
}
/* gets() without the overflow: reads at most 511 characters */
char* gets(char* s) {
    char* r = fgets(s, 512, stdin);
    if (r) { size_t n = strlen(s); if (n && s[n - 1] == '\n') s[n - 1] = 0; }
    return r;
}
int feof(FILE* f) { return f->eof; }
int ferror(FILE* f) { return f->err; }
void clearerr(FILE* f) { f->eof = 0; f->err = 0; }
size_t fwrite(const void* p, size_t size, size_t n, FILE* f) {
    const char* c = p;
    size_t total = size * n, i;
    for (i = 0; i < total; ++i) if (fputc(c[i], f) == EOF) break;
    return size ? i / size : 0;
}
size_t fread(void* p, size_t size, size_t n, FILE* f) {
    char* c = p;
    size_t total = size * n, i;
    int ch;
    for (i = 0; i < total; ++i) { ch = fgetc(f); if (ch == EOF) break; c[i] = (char)ch; }
    return size ? i / size : 0;
}
FILE* fopen(const char* path, const char* mode) {
    FILE* f;
    int slot = -1, i, n, cap;
    for (i = 0; i < 16; ++i) if (!__kcc_open[i]) { slot = i; break; }
    if (slot < 0 || strlen(path) >= 160) return NULL;
    f = calloc(1, sizeof(FILE));
    if (!f) return NULL;
    strcpy(f->path, path);
    if (mode[0] == 'r') {
        f->kind = __KCC_READ;
        cap = 16 * 1024;
        for (;;) {
            f->buf = realloc(f->buf, cap);
            if (!f->buf) { free(f); return NULL; }
            n = __API->readfile(path, f->buf, cap);
            if (n < 0) { free(f->buf); free(f); return NULL; }
            if (n < cap || cap >= 1024 * 1024) break;
            cap *= 2;
        }
        f->len = n; f->cap = cap;
    } else if (mode[0] == 'w' || mode[0] == 'a') {
        f->kind = __KCC_WRITE;
        f->append = (mode[0] == 'a');
    } else { free(f); return NULL; }
    __kcc_open[slot] = f;
    return f;
}
int fflush(FILE* f) {
    if (!f || f->kind == __KCC_CON_OUT) { __kcc_con_flush(); return 0; }
    if (f->kind == __KCC_WRITE && (f->len || !f->append)) {
        int r = __API->writefile(f->path, f->buf ? f->buf : "", f->len, f->append);
        if (r < 0 || r != f->len) { f->err = 1; return EOF; }
        f->append = 1;                  /* later flushes add to the file */
        f->len = 0;
    }
    return 0;
}
int fclose(FILE* f) {
    int i, r = 0;
    if (!f || f == stdin || f == stdout || f == stderr) return 0;
    if (f->kind == __KCC_WRITE) r = fflush(f);
    for (i = 0; i < 16; ++i) if (__kcc_open[i] == f) __kcc_open[i] = NULL;
    free(f->buf);
    free(f);
    return r;
}
int fseek(FILE* f, long off, int whence) {
    if (f->kind != __KCC_READ) return -1;
    if (whence == SEEK_SET) f->pos = off;
    else if (whence == SEEK_CUR) f->pos += off;
    else f->pos = f->len + off;
    if (f->pos < 0) f->pos = 0;
    if (f->pos > f->len) f->pos = f->len;
    f->eof = 0;
    return 0;
}
long ftell(FILE* f) { return f->kind == __KCC_READ ? f->pos : f->len; }
void rewind(FILE* f) { fseek(f, 0, SEEK_SET); }
int remove(const char* path) { return __API->remove(path) < 0 ? -1 : 0; }
int rename(const char* from, const char* to) { return __API->rename(from, to) < 0 ? -1 : 0; }
/* Runs a command line like the shell ("ls", "./other 1 2") and returns its
   exit code, or -1 if it could not be started. */
int system(const char* cmd) {
    int code = -1;
    if (!cmd) return 1;
    fflush(stdout);
    if (__API->run(cmd, 0, 0, &code) < 0) return -1;
    return code;
}

/* Whole-file helpers */
int readfile(const char* path, char* buf, int max) { return __API->readfile(path, buf, max); }
int writefile(const char* path, const void* data, int len) { return __API->writefile(path, data, len, 0); }
int appendfile(const char* path, const void* data, int len) { return __API->writefile(path, data, len, 1); }

/* ---- printf family ---- */
typedef void (*__kcc_out_fn)(void* ctx, int c);

static int __kcc_format(__kcc_out_fn out, void* ctx, const char* fmt, va_list ap) {
    int count = 0;
    char buf[40];
    while (*fmt) {
        int left = 0, zero = 0, plus = 0, space = 0, alt = 0, width = 0, prec = -1;
        int base = 10, upper = 0, neg = 0, len, i, pad;
        unsigned u = 0;
        const char* s = NULL;
        const char* prefix = "";
        char c;
        if (*fmt != '%') { out(ctx, *fmt++); ++count; continue; }
        ++fmt;
        for (;; ++fmt) {
            if (*fmt == '-') left = 1;
            else if (*fmt == '0') zero = 1;
            else if (*fmt == '+') plus = 1;
            else if (*fmt == ' ') space = 1;
            else if (*fmt == '#') alt = 1;
            else break;
        }
        if (*fmt == '*') { width = va_arg(ap, int); if (width < 0) { left = 1; width = -width; } ++fmt; }
        else while (isdigit(*fmt)) width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            ++fmt; prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); ++fmt; }
            else while (isdigit(*fmt)) prec = prec * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z' || *fmt == 'j' || *fmt == 't') ++fmt;
        c = *fmt;
        if (!c) break;
        ++fmt;
        switch (c) {
            case 'd': case 'i': {
                int v = va_arg(ap, int);
                if (v < 0) { neg = 1; u = -(unsigned)v; } else u = v;
                break;
            }
            case 'u': u = va_arg(ap, unsigned); break;
            case 'x': u = va_arg(ap, unsigned); base = 16; if (alt && u) prefix = "0x"; break;
            case 'X': u = va_arg(ap, unsigned); base = 16; upper = 1; if (alt && u) prefix = "0X"; break;
            case 'o': u = va_arg(ap, unsigned); base = 8; if (alt && u) prefix = "0"; break;
            case 'p': u = (unsigned)va_arg(ap, void*); base = 16; prefix = "0x"; break;
            case 'c': buf[0] = (char)va_arg(ap, int); buf[1] = 0; s = buf; len = 1; break;
            case 's':
                s = va_arg(ap, char*);
                if (!s) s = "(null)";
                len = strlen(s);
                if (prec >= 0 && prec < len) len = prec;
                break;
            case '%': out(ctx, '%'); ++count; continue;
            default: out(ctx, '%'); out(ctx, c); count += 2; continue;
        }
        if (s) {
            pad = width - len;
            if (!left) for (; pad > 0; --pad) { out(ctx, ' '); ++count; }
            for (i = 0; i < len; ++i) { out(ctx, s[i]); ++count; }
            for (; pad > 0; --pad) { out(ctx, ' '); ++count; }
            continue;
        }
        {
            /* digits, reversed */
            const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
            int nd = 0, ndig, nsign, total;
            char sign = neg ? '-' : plus ? '+' : space ? ' ' : 0;
            do { buf[nd++] = digits[u % base]; u /= base; } while (u);
            if (prec == 0 && nd == 1 && buf[0] == '0') nd = 0;
            ndig = (prec > nd) ? prec : nd;
            nsign = (sign ? 1 : 0) + strlen(prefix);
            total = ndig + nsign;
            pad = width - total;
            if (!left && !(zero && prec < 0)) for (; pad > 0; --pad) { out(ctx, ' '); ++count; }
            if (sign) { out(ctx, sign); ++count; }
            for (i = 0; prefix[i]; ++i) { out(ctx, prefix[i]); ++count; }
            if (!left && zero && prec < 0) for (; pad > 0; --pad) { out(ctx, '0'); ++count; }
            for (i = nd; i < ndig; ++i) { out(ctx, '0'); ++count; }
            while (nd > 0) { out(ctx, buf[--nd]); ++count; }
            for (; pad > 0; --pad) { out(ctx, ' '); ++count; }
        }
    }
    return count;
}

struct __kcc_sbuf { char* p; int n; int max; };
static void __kcc_out_str(void* ctx, int c) {
    struct __kcc_sbuf* b = ctx;
    if (b->n + 1 < b->max) b->p[b->n] = (char)c;
    b->n++;
}
static void __kcc_out_file(void* ctx, int c) { fputc(c, ctx); }

int vfprintf(FILE* f, const char* fmt, va_list ap) {
    int n = __kcc_format(__kcc_out_file, f, fmt, ap);
    if (f->kind == __KCC_CON_OUT) __kcc_con_flush();
    return n;
}
int fprintf(FILE* f, const char* fmt, ...) {
    va_list ap; int n;
    va_start(ap, fmt); n = vfprintf(f, fmt, ap); va_end(ap);
    return n;
}
int vprintf(const char* fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }
int printf(const char* fmt, ...) {
    va_list ap; int n;
    va_start(ap, fmt); n = vfprintf(stdout, fmt, ap); va_end(ap);
    return n;
}
int vsnprintf(char* s, size_t max, const char* fmt, va_list ap) {
    struct __kcc_sbuf b;
    int n;
    b.p = s; b.n = 0; b.max = max;
    n = __kcc_format(__kcc_out_str, &b, fmt, ap);
    if (max > 0) s[b.n < (int)max ? b.n : (int)max - 1] = 0;
    return n;
}
int snprintf(char* s, size_t max, const char* fmt, ...) {
    va_list ap; int n;
    va_start(ap, fmt); n = vsnprintf(s, max, fmt, ap); va_end(ap);
    return n;
}
int vsprintf(char* s, const char* fmt, va_list ap) { return vsnprintf(s, 0x7FFFFFFF, fmt, ap); }
int sprintf(char* s, const char* fmt, ...) {
    va_list ap; int n;
    va_start(ap, fmt); n = vsnprintf(s, 0x7FFFFFFF, fmt, ap); va_end(ap);
    return n;
}

/* ---- scanf family: %d %i %u %x %o %c %s %[...] not supported ---- */
struct __kcc_in { FILE* f; const char* s; int pos; };
static int __kcc_in_get(struct __kcc_in* in) {
    if (in->s) { int c = (unsigned char)in->s[in->pos]; if (!c) return EOF; in->pos++; return c; }
    return fgetc(in->f);
}
static void __kcc_in_unget(struct __kcc_in* in, int c) {
    if (c == EOF) return;
    if (in->s) in->pos--; else ungetc(c, in->f);
}
static int __kcc_scan(struct __kcc_in* in, const char* fmt, va_list ap) {
    int assigned = 0, c;
    while (*fmt) {
        if (isspace(*fmt)) {
            while (isspace(*fmt)) ++fmt;
            do c = __kcc_in_get(in); while (isspace(c));
            __kcc_in_unget(in, c);
            continue;
        }
        if (*fmt != '%') {
            c = __kcc_in_get(in);
            if (c != *fmt) { __kcc_in_unget(in, c); return assigned; }
            ++fmt;
            continue;
        }
        ++fmt;
        {
            int skip = 0, width = 0, base = 10, neg = 0, any = 0, d;
            unsigned v = 0;
            char conv;
            if (*fmt == '*') { skip = 1; ++fmt; }
            while (isdigit(*fmt)) width = width * 10 + (*fmt++ - '0');
            while (*fmt == 'l' || *fmt == 'h') ++fmt;
            conv = *fmt++;
            if (conv == '%') { c = __kcc_in_get(in); if (c != '%') return assigned; continue; }
            if (conv == 'c') {
                c = __kcc_in_get(in);
                if (c == EOF) return assigned ? assigned : EOF;
                if (!skip) { *va_arg(ap, char*) = (char)c; ++assigned; }
                continue;
            }
            do c = __kcc_in_get(in); while (isspace(c));
            if (c == EOF) return assigned ? assigned : EOF;
            if (conv == 's') {
                char* out = skip ? NULL : va_arg(ap, char*);
                int n = 0;
                while (c != EOF && !isspace(c) && (!width || n < width)) {
                    if (out) out[n] = (char)c;
                    ++n;
                    c = __kcc_in_get(in);
                }
                __kcc_in_unget(in, c);
                if (out) { out[n] = 0; ++assigned; }
                continue;
            }
            if (conv == 'x' || conv == 'X') base = 16;
            else if (conv == 'o') base = 8;
            else if (conv == 'i') base = 0;
            else if (conv != 'd' && conv != 'u') return assigned;
            if (c == '-' || c == '+') { neg = (c == '-'); c = __kcc_in_get(in); }
            if (base == 0) {
                base = 10;
                if (c == '0') {
                    base = 8; any = 1;
                    c = __kcc_in_get(in);
                    if (c == 'x' || c == 'X') { base = 16; any = 0; c = __kcc_in_get(in); }
                }
            }
            for (;;) {
                if (isdigit(c)) d = c - '0';
                else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
                else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
                else break;
                if (d >= base) break;
                v = v * base + d; any = 1;
                c = __kcc_in_get(in);
            }
            __kcc_in_unget(in, c);
            if (!any) return assigned;
            if (!skip) { *va_arg(ap, int*) = neg ? -(int)v : (int)v; ++assigned; }
        }
    }
    return assigned;
}
int vfscanf(FILE* f, const char* fmt, va_list ap) {
    struct __kcc_in in;
    in.f = f; in.s = NULL; in.pos = 0;
    return __kcc_scan(&in, fmt, ap);
}
int fscanf(FILE* f, const char* fmt, ...) {
    va_list ap; int n;
    va_start(ap, fmt); n = vfscanf(f, fmt, ap); va_end(ap);
    return n;
}
int scanf(const char* fmt, ...) {
    va_list ap; int n;
    va_start(ap, fmt); n = vfscanf(stdin, fmt, ap); va_end(ap);
    return n;
}
int sscanf(const char* s, const char* fmt, ...) {
    struct __kcc_in in;
    va_list ap; int n;
    in.f = NULL; in.s = s; in.pos = 0;
    va_start(ap, fmt); n = __kcc_scan(&in, fmt, ap); va_end(ap);
    return n;
}

/* ---- KOs extras ---- */
int cpu_count(void) { return __SYS->cpu_count ? __SYS->cpu_count() : 1; }
/* Runs fn(arg) on any free processor; only compute in it (no printf). */
unsigned thread_create(void (*fn)(void*), void* arg) { return __SYS->thread_create(fn, arg, -1); }
int thread_join(unsigned tid) { return __SYS->thread_join(tid); }
int system_mkdir(const char* path) { return __API->mkdir(path, 1); }
int chdir(const char* path) { return __API->chdir(path); }
const char* getcwd_str(void) { return __API->cwd; }

/* ---- program start and exit ---- */
void __kcc_assert_fail(const char* e, const char* file, int line) {
    fprintf(stderr, "%s:%d: assertion failed: %s\n", file, line, e);
    exit(134);
}
void abort(void) { __kcc_con_flush(); __API->puts("abort\n"); __builtin_exit(134); }
void exit(int code) {
    int i;
    for (i = 0; i < 16; ++i) if (__kcc_open[i]) fclose(__kcc_open[i]);
    __kcc_con_flush();
    __builtin_exit(code);
}
static char* __kcc_argv[33];
int __kcc_start(void) {
    int argc = __API->get_argc(), i, r;
    if (argc > 32) argc = 32;
    for (i = 0; i < argc; ++i) __kcc_argv[i] = (char*)__API->get_arg(i);
    __kcc_argv[argc] = NULL;
    r = main(argc, __kcc_argv);
    exit(r);
    return r;
}
