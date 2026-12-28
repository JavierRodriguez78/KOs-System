// cube3d: a textured cube drawn by the 3D renderer (<kos/gfx3d.h>) and
// shown with the graphics API (<kos/gfx.h>). It never touches the
// framebuffer: the CPU renders each frame into the program's own buffer, a
// 3D device where it likes, and kos_g3d_present shows it.
//
//   cube3d                 320x240 window
//   cube3d WIDTH HEIGHT    another size, up to 640x480
//   --software             always the CPU renderer (to compare)
//   --hardware             a 3D device or nothing: fails, with the reason,
//                          when there is no usable one
//   --copy                 look at every frame in memory, as a program that
//                          uses its pixels would: the device's are copied
//                          back after each draw (to compare)
//   --bench SECONDS        spin for that long and quit (no keys needed); the
//                          first 2 s (shaders, first uploads) are not counted
//   --log FILE             add the result to FILE as one line (with --bench:
//                          tools/gpu_profile.py reads it, kernel/docs/virtio_gpu.md)
//
// It prints which renderer draws and why ("CPU (auto: no 3D device)"), and
// the window title says it too. Without an option a ready 3D device is
// used and otherwise the CPU (kernel/docs/gfx3d.md#backends).
//
// Keys (while the window has the focus):
//   arrows      turn the cube (held: 90 degrees per second)
//   space       stop / start spinning on its own
//   z / x       move the camera closer / farther
//   t           texture on / off (vertex colours)
//   m           texture tinted by the vertex colours on / off
//   c           back-face culling on / off
//   d           depth buffer on / off
//   Esc, close  quit
//
// The cube starts with culling OFF and depth ON: the back faces are drawn
// and hidden by the depth buffer alone. Turning culling on must not change
// the picture; turning depth off then shows the back faces through.
//
// The frame is green while the window has the keyboard and grey when it
// does not. Every 5 seconds, and on exit, the program prints its frame
// rate and how long rendering takes. Needs the graphical desktop.

#ifdef KOS_RING3_GRAPHICS_DEMO
#include "../user/gfx_demo_runtime.h"
#else
#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>
#include <lib/libc/net.h>
#endif
#include <kos/gfx.h>
#include <kos/gfx3d.h>

#ifdef KOS_RING3_GRAPHICS_DEMO
#include <kos/user_media.h>
#define MAX_W KOS_USER_GFX_WIDTH
#define MAX_H KOS_USER_GFX_HEIGHT
#else
#define MAX_W 640
#define MAX_H 480
#endif
#define TEX 64
#define BORDER 2
#define TURN_PER_S KOS_G3D_DEG(90)
#define SPIN_PER_S KOS_G3D_DEG(40)

static uint32_t g_color[MAX_W * MAX_H];
static uint32_t g_depth[MAX_W * MAX_H];
static uint32_t g_texels[TEX * TEX];
static kos_g3d_context_t g_ctx;

#define P KOS_FX_ONE
#define N (-KOS_FX_ONE)

// 6 faces x 4 corners, each face listed from its top-left corner as seen
// from outside: position, texture coordinates, colour without texture
static const kos_g3d_vertex_t k_cube[24] = {
    { N, P, P, 0, 0, 0xE04040 }, { P, P, P, P, 0, 0xE0A040 }, { P, N, P, P, P, 0xE0E040 }, { N, N, P, 0, P, 0xE04090 },  // +z
    { P, P, P, 0, 0, 0x40E040 }, { P, P, N, P, 0, 0x40E0A0 }, { P, N, N, P, P, 0x40A0E0 }, { P, N, P, 0, P, 0x40E040 },  // +x
    { N, P, N, 0, 0, 0x4040E0 }, { P, P, N, P, 0, 0x9040E0 }, { P, P, P, P, P, 0xE040E0 }, { N, P, P, 0, P, 0x4090E0 },  // +y
    { P, P, N, 0, 0, 0xE0E0E0 }, { N, P, N, P, 0, 0xA0A0A0 }, { N, N, N, P, P, 0x606060 }, { P, N, N, 0, P, 0xA0A0A0 },  // -z
    { N, P, N, 0, 0, 0x40E0E0 }, { N, P, P, P, 0, 0x40A0E0 }, { N, N, P, P, P, 0x4060E0 }, { N, N, N, 0, P, 0x40E0E0 },  // -x
    { N, N, P, 0, 0, 0xE09040 }, { P, N, P, P, 0, 0xE06040 }, { P, N, N, P, P, 0xA04020 }, { N, N, N, 0, P, 0xE09040 },  // -y
};
static uint16_t g_indices[36];

// A checkerboard of 8x8 squares tinted by position, with a red square in
// the texel (0, 0) corner so the orientation of each face shows
static void make_texture(void) {
    for (uint32_t y = 0; y < TEX; ++y)
        for (uint32_t x = 0; x < TEX; ++x) {
            const int light = ((x / 8) + (y / 8)) & 1;
            g_texels[y * TEX + x] = light ? KOS_GFX_RGB(236, 236, 226)
                                          : KOS_GFX_RGB(30, 50 + x * 2, 110 + y * 2);
        }
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t x = 0; x < 8; ++x) g_texels[y * TEX + x] = KOS_GFX_RGB(220, 40, 40);
}

// The border is drawn with triangles as the rest: the pixels may never be in
// g_color. Without matrices x and y go from -1 to 1 and z from 0, the nearest
static int32_t frame_border(uint32_t w, uint32_t h, uint32_t c) {
    const kos_fx r = KOS_FX_ONE - KOS_FX_RATIO(2 * BORDER, (int32_t)w), l = -r;
    const kos_fx t = KOS_FX_ONE - KOS_FX_RATIO(2 * BORDER, (int32_t)h), b = -t;
    const kos_g3d_vertex_t v[8] = {
        { N, P, 16, 0, 0, c }, { P, P, 16, 0, 0, c }, { P, N, 16, 0, 0, c }, { N, N, 16, 0, 0, c },
        { l, t, 16, 0, 0, c }, { r, t, 16, 0, 0, c }, { r, b, 16, 0, 0, c }, { l, b, 16, 0, 0, c },
    };
    static const uint16_t idx[24] = { 0,4,5, 0,5,1, 1,5,6, 1,6,2, 2,6,7, 2,7,3, 3,7,4, 3,4,0 };
    kos_g3d_mat4_t id;
    kos_g3d_mat4_identity(&id);
    kos_g3d_set_projection(&g_ctx, &id);
    kos_g3d_set_view(&g_ctx, &id);
    kos_g3d_set_model(&g_ctx, &id);
    kos_g3d_set_texture(&g_ctx, (const kos_g3d_texture_t*)0);
    kos_g3d_set_cull(&g_ctx, KOS_G3D_CULL_NONE);
    return kos_g3d_draw_indexed(&g_ctx, v, 8, idx, 24);
}

// What a frame shows
static struct {
    kos_g3d_mat4_t proj, view, model;
    kos_g3d_texture_t tex;
    int texture_on, cull_on, focused, tint_on;
} g_scene;

static int32_t draw_frame(uint32_t w, uint32_t h) {
    int32_t r = kos_g3d_clear(&g_ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, KOS_GFX_RGB(16, 24, 40));
    if (r != KOS_GFX_OK) return r;
    kos_g3d_set_projection(&g_ctx, &g_scene.proj);
    kos_g3d_set_view(&g_ctx, &g_scene.view);
    kos_g3d_set_model(&g_ctx, &g_scene.model);
    kos_g3d_set_texture(&g_ctx, g_scene.texture_on ? &g_scene.tex : (const kos_g3d_texture_t*)0);
    kos_g3d_set_cull(&g_ctx, g_scene.cull_on ? KOS_G3D_CULL_BACK : KOS_G3D_CULL_NONE);
    if (kos_g3d_set_texture_mode(&g_ctx, g_scene.tint_on ? KOS_G3D_TEXTURE_MODULATE : KOS_G3D_TEXTURE_REPLACE) != KOS_GFX_OK) {
        kos_printf("cube3d: this 3D device cannot tint textures\n");
        g_scene.tint_on = 0;
    }
    r = kos_g3d_draw_indexed(&g_ctx, k_cube, 24, g_indices, 36);
    if (r != KOS_GFX_OK) return r;
    return frame_border(w, h, g_scene.focused ? KOS_GFX_RGB(32, 192, 64) : KOS_GFX_RGB(96, 96, 96));
}

static uint32_t parse(const char* s) {
    uint32_t v = 0;
    while (s && *s >= '0' && *s <= '9') v = v * 10 + (uint32_t)(*s++ - '0');
    return v;
}

static const char* on_off(int v) { return v ? "on" : "off"; }

static const char* mode_name(uint32_t m) {
    return m == KOS_G3D_MODE_SOFTWARE ? "software" : m == KOS_G3D_MODE_HARDWARE ? "hardware" : "auto";
}

static const char* frames_name(uint32_t f) {
    return f == KOS_G3D_FRAMES_DEVICE ? "shown by the device, no copy"
         : f == KOS_G3D_FRAMES_COPIED ? "copied from the device (diagnostic copy)" : "drawn in memory";
}

static const char* backend_name(uint32_t b) {
    return b == KOS_G3D_BACKEND_DEVICE ? "3D device" : b == KOS_G3D_BACKEND_CPU ? "CPU" : "none";
}

int main(void) {
    uint32_t w = 320, h = 240;
    kos_g3d_options_t opts = { sizeof opts, KOS_G3D_MODE_AUTO, KOS_G3D_FLAG_DEVICE_PIXELS };
    const char* size_args[2];
    const char* log_path = 0;
    uint32_t bench_ms = 0;
    int sizes = 0;
    for (int i = 1; i < kos_argc(); ++i) {
        const char* a = (const char*)kos_argv(i);
        if ((strcmp(a, "--bench") == 0 || strcmp(a, "--log") == 0) && i + 1 < kos_argc()) {
            const char* v = (const char*)kos_argv(++i);
            if (a[2] == 'b') bench_ms = parse(v) * 1000u;
            else log_path = v;
            continue;
        }
        if (strcmp(a, "--software") == 0) opts.mode = KOS_G3D_MODE_SOFTWARE;
        else if (strcmp(a, "--hardware") == 0) opts.mode = KOS_G3D_MODE_HARDWARE;
        else if (strcmp(a, "--copy") == 0) opts.flags = 0;
        else if (strcmp(a, "--auto") == 0) opts.mode = KOS_G3D_MODE_AUTO;
        else if (sizes < 2) size_args[sizes++] = a;
        else {
            kos_printf("cube3d: usage: cube3d [WIDTH HEIGHT] [--software | --hardware] [--copy] [--bench SECONDS] [--log FILE]\n");
            return 1;
        }
    }
    if (sizes == 1) {
        kos_printf("cube3d: give both WIDTH and HEIGHT\n");
        return 1;
    }
    if (sizes == 2) {
        w = parse(size_args[0]);
        h = parse(size_args[1]);
        if (w < 64 || h < 64 || w > MAX_W || h > MAX_H) {
            kos_printf("cube3d: size must be from 64x64 to %ux%u\n", MAX_W, MAX_H);
            return 1;
        }
    }
    for (int f = 0; f < 6; ++f) {                 // two counter-clockwise triangles per face
        const uint16_t b = (uint16_t)(f * 4);
        const uint16_t tri[6] = { b, (uint16_t)(b + 3), (uint16_t)(b + 2), b, (uint16_t)(b + 2), (uint16_t)(b + 1) };
        memcpy(&g_indices[f * 6], tri, sizeof tri);
    }
    make_texture();

    // Choose the renderer before opening the window: --hardware without a
    // usable device stops here, with the reason
    kos_g3d_target_t target = { g_color, w, h, w * 4 };
    kos_g3d_backend_info_t info;
    memset(&info, 0, sizeof info);
    info.struct_size = sizeof info;
    int32_t r = kos_g3d_init_ex(&g_ctx, &target, g_depth, KOS_G3D_DEPTH_BYTES(w, h), &opts, &info);
    if (r != KOS_GFX_OK) {
        kos_printf("cube3d: no renderer (%s mode): %s%s%s\n", mode_name(opts.mode),
                   kos_g3d_reason_text(info.reason), info.device_name[0] ? ", device " : "", info.device_name);
        return 1;
    }
    kos_printf("cube3d: renderer %s (%s: %s)%s%s\n", backend_name(info.backend), mode_name(opts.mode),
               kos_g3d_reason_text(info.reason), info.device_name[0] ? ", device " : "", info.device_name);

    kos_printf("cube3d: frames %s\n", frames_name(info.frames));

    kos_gfx_window_desc_t d;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_GFX_ABI_VERSION;
    d.width = w;
    d.height = h;
    d.format = KOS_GFX_FORMAT_XRGB8888;
    snprintf(d.title, sizeof d.title, "cube3d %ux%u %s", w, h, info.backend == KOS_G3D_BACKEND_DEVICE ? "GPU" : "CPU");
    kos_gfx_window_t win;
    r = kos_gfx_open(&d, &win);
    if (r == KOS_GFX_E_UNAVAILABLE) {
        kos_printf("cube3d: needs the graphical desktop (this is text mode)\n");
        kos_g3d_destroy(&g_ctx);
        return 1;
    }
    if (r != KOS_GFX_OK) {
        kos_printf("cube3d: cannot open a window (error %d)\n", r);
        kos_g3d_destroy(&g_ctx);
        return 1;
    }

    int depth_on = 1, spinning = 1;
    g_scene.tex.pixels = g_texels;
    g_scene.tex.width = g_scene.tex.height = TEX;
    g_scene.tex.stride = TEX * 4;
    g_scene.texture_on = g_scene.focused = 1;
    kos_g3d_mat4_perspective(&g_scene.proj, KOS_G3D_DEG(60), (kos_fx)((w << 16) / h), KOS_FX(0.1), KOS_FX_INT(100));

    kos_printf("cube3d %ux%u: arrows turn, space spins, z/x zoom, t texture, m tint, c culling, d depth, Esc quits\n", w, h);
    kos_printf("cube3d: culling %s, depth %s\n", on_off(g_scene.cull_on), on_off(depth_on));

    int32_t yaw = KOS_G3D_DEG(30), pitch = KOS_G3D_DEG(20);
    kos_fx distance = KOS_FX_INT(4);
    int held_l = 0, held_r = 0, held_u = 0, held_d = 0, quit = 0, lost = 0;
    uint32_t frames = 0, period_frames = 0, render_us = 0, period_render_us = 0, present_us = 0;
    uint32_t start = kos_uptime_ms();
    const uint32_t bench_start = start;
    int warm = !bench_ms;
    uint32_t last = start, period_start = start;

    while (!quit) {
        kos_gfx_event_t ev;
        while ((r = kos_gfx_next_event(win, &ev, 0)) > 0) {
            if (ev.type == KOS_GFX_EVENT_CLOSE) { quit = 1; break; }
            if (ev.type == KOS_GFX_EVENT_FOCUS_IN) g_scene.focused = 1;
            if (ev.type == KOS_GFX_EVENT_FOCUS_OUT) { g_scene.focused = 0; held_l = held_r = held_u = held_d = 0; }
            if (ev.type != KOS_GFX_EVENT_KEY_DOWN && ev.type != KOS_GFX_EVENT_KEY_UP) continue;
            const int down = ev.type == KOS_GFX_EVENT_KEY_DOWN;
            switch (ev.key) {
                case KOS_GFX_KEY_LEFT: held_l = down; break;
                case KOS_GFX_KEY_RIGHT: held_r = down; break;
                case KOS_GFX_KEY_UP: held_u = down; break;
                case KOS_GFX_KEY_DOWN: held_d = down; break;
                default: break;
            }
            if (!down || (ev.flags & KOS_GFX_EVF_REPEAT)) continue;
            switch (ev.key) {
                case KOS_GFX_KEY_ESCAPE: quit = 1; break;
                case KOS_GFX_KEY_SPACE: spinning = !spinning; break;
                case 'z': if (distance > KOS_FX(2.5)) distance -= KOS_FX(0.25); break;
                case 'x': if (distance < KOS_FX_INT(12)) distance += KOS_FX(0.25); break;
                case 't':
                    g_scene.texture_on = !g_scene.texture_on;
                    kos_printf("cube3d: texture %s\n", on_off(g_scene.texture_on));
                    break;
                case 'm':
                    g_scene.tint_on = !g_scene.tint_on;
                    kos_printf("cube3d: texture tinted by the vertex colours %s\n", on_off(g_scene.tint_on));
                    break;
                case 'c':
                    g_scene.cull_on = !g_scene.cull_on;
                    kos_printf("cube3d: culling %s, depth %s\n", on_off(g_scene.cull_on), on_off(depth_on));
                    break;
                case 'd':
                    depth_on = !depth_on;          // a context without a depth buffer paints in order
                    if (kos_g3d_init_ex(&g_ctx, &target, depth_on ? g_depth : (uint32_t*)0,
                                        KOS_G3D_DEPTH_BYTES(w, h), &opts, &info) != KOS_GFX_OK) {
                        kos_printf("cube3d: renderer lost: %s\n", kos_g3d_reason_text(info.reason));
                        quit = 1;
                        break;
                    }
                    kos_printf("cube3d: culling %s, depth %s\n", on_off(g_scene.cull_on), on_off(depth_on));
                    break;
                default: break;
            }
        }
        if (r < 0) { kos_printf("cube3d: next_event error %d\n", r); break; }
        if (quit) break;

        const uint32_t now = kos_uptime_ms();
        if (!warm && now - bench_start >= 2000) {    // the bench counts from here
            warm = 1;
            start = period_start = now;
            frames = period_frames = render_us = period_render_us = present_us = 0;
        }
        if (bench_ms && now - bench_start >= bench_ms + 2000) break;
        uint32_t dt = now - last;
        last = now;
        if (dt > 100) dt = 100;                    // after a stall, do not jump
        yaw += (int32_t)((held_r - held_l) * TURN_PER_S * (int32_t)dt / 1000);
        pitch += (int32_t)((held_d - held_u) * TURN_PER_S * (int32_t)dt / 1000);
        if (spinning) yaw += (int32_t)(SPIN_PER_S * (int32_t)dt / 1000);

        // Camera on +Z looking at the cube; the cube turns by yaw and pitch
        kos_g3d_mat4_t ry, rx;
        kos_g3d_mat4_translate(&g_scene.view, 0, 0, -distance);
        kos_g3d_mat4_rotate_y(&ry, yaw);
        kos_g3d_mat4_rotate_x(&rx, pitch);
        kos_g3d_mat4_mul(&g_scene.model, &rx, &ry);

        const uint32_t t0 = kos_uptime_us();
        int32_t fr = draw_frame(w, h);
        uint32_t t1 = kos_uptime_us();
        if (fr == KOS_GFX_OK) fr = kos_g3d_present(&g_ctx, win);
        if (fr == KOS_GFX_E_DEVICE_LOST) {
            kos_g3d_backend_info(&g_ctx, &info);
            if (info.backend != KOS_G3D_BACKEND_CPU) {          // hardware mode: nothing left to draw with
                kos_printf("cube3d: stopped (%s mode): %s\n", mode_name(info.mode), kos_g3d_reason_text(info.reason));
                lost = 1;
                break;
            }
            kos_printf("cube3d: 3D device lost, the CPU draws from now on\n");
            fr = draw_frame(w, h);
            t1 = kos_uptime_us();
            if (fr == KOS_GFX_OK) fr = kos_g3d_present(&g_ctx, win);
        }
        if (fr != KOS_GFX_OK) {
            kos_printf("cube3d: frame failed (error %d)\n", fr);
            lost = 1;
            break;
        }
        present_us += kos_uptime_us() - t1;
        render_us += t1 - t0;
        period_render_us += t1 - t0;
        ++frames;
        ++period_frames;

        if (now - period_start >= 5000) {
            const uint32_t ms = now - period_start;
            kos_printf("cube3d: %u fps, %u.%u ms per frame (render %u.%u ms)\n",
                       period_frames * 1000 / ms, ms / period_frames, (ms * 10 / period_frames) % 10,
                       period_render_us / period_frames / 1000, (period_render_us / period_frames / 100) % 10);
            period_start = now;
            period_frames = 0;
            period_render_us = 0;
        }
    }

    const uint32_t ms = kos_uptime_ms() - start;
    kos_g3d_backend_info(&g_ctx, &info);
    kos_g3d_destroy(&g_ctx);
    kos_gfx_close(win);
    if (frames && ms) {
        kos_printf("cube3d: %ux%u, %u frames in %u ms: %u fps, %u.%u ms per frame, render %u.%u ms, present %u.%u ms\n",
                   w, h, frames, ms, frames * 1000 / ms, ms / frames, (ms * 10 / frames) % 10,
                   render_us / frames / 1000, (render_us / frames / 100) % 10,
                   present_us / frames / 1000, (present_us / frames / 100) % 10);
    }
    if (log_path) {
        // One line: size, renderer, frames, then times in microseconds
        char line[256];
        const int n = snprintf(line, sizeof line,
            "cube3d size=%ux%u backend=%s frames=%s count=%u ms=%u frame_us=%u render_us=%u present_us=%u lost=%d device=%s\n",
            w, h, info.backend == KOS_G3D_BACKEND_DEVICE ? "device" : "cpu",
            info.frames == KOS_G3D_FRAMES_DEVICE ? "device" : info.frames == KOS_G3D_FRAMES_COPIED ? "copied" : "memory",
            frames, ms, frames ? ms * 1000u / frames : 0, frames ? render_us / frames : 0,
            frames ? present_us / frames : 0, lost, info.device_name[0] ? info.device_name : "-");
        if (n > 0 && (unsigned)n < sizeof line && kos_writefile((const int8_t*)log_path, (const uint8_t*)line, (uint32_t)n, 1) != n)
            kos_printf("cube3d: cannot write %s\n", log_path);
    }
    return lost;
}
