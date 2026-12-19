#include <graphics/render_backend.hpp>
#include <common/hot.hpp>

#include <graphics/gpu_accel.hpp>
#include <drivers/gpu/vmsvga.hpp>
#include <drivers/gpu/virtio_display.hpp>
#include <console/logger.hpp>
#include <lib/string.hpp>
#include <memory/heap.hpp>

namespace kos {
namespace gfx {
namespace render {

namespace {

using kos::common::uint8_t;
using kos::common::uint32_t;

struct BackendState {
    bool ready;
    bool gpu_backend;
    uint8_t bpp;
    uint32_t width;
    uint32_t height;
    uint32_t pitch_bytes;
    uint8_t* framebuffer_base;
    uint32_t* backbuffer;
};

BackendState g_state = {false, false, 0, 0, 0, 0, nullptr, nullptr};

// The surfaces of the frame in the backbuffer, the lowest first
namespace display = kos::drivers::gpu::virtio_display;
display::Surface g_surfaces[display::kMaxSurfaces];
uint32_t g_surface_count = 0;

static inline uint32_t MinU32(uint32_t a, uint32_t b) { return (a < b) ? a : b; }

} // namespace

bool Initialize(uint32_t width,
                uint32_t height,
                uint32_t pitch_bytes,
                uint8_t bpp,
                uint8_t* framebuffer_base,
                bool gpu_backend) {
    g_state.ready = false;
    g_state.gpu_backend = gpu_backend;
    g_state.bpp = bpp;
    g_state.width = width;
    g_state.height = height;
    g_state.pitch_bytes = pitch_bytes;
    g_state.framebuffer_base = framebuffer_base;
    g_state.backbuffer = nullptr;

    const uint32_t bytes = width * height * 4u;
    g_state.backbuffer = (uint32_t*)kos::memory::Heap::Alloc(bytes, 4096);
    if (!g_state.backbuffer) {
        kos::console::Logger::Log("[RENDER] Backbuffer alloc failed");
        return false;
    }

    for (uint32_t i = 0; i < width * height; ++i) {
        g_state.backbuffer[i] = 0xFF000000u;
    }


    g_state.ready = true;
    return true;
}

void Shutdown() {
    g_state.ready = false;
    g_state.gpu_backend = false;
    g_state.framebuffer_base = nullptr;
    g_state.backbuffer = nullptr;
    g_state.width = 0;
    g_state.height = 0;
    g_state.pitch_bytes = 0;
    g_state.bpp = 0;
}

SurfaceView GetBackbuffer() {
    SurfaceView view = {g_state.backbuffer, g_state.width, g_state.height, g_state.width};
    return view;
}

KOS_IN_ONE_PAGE(512)
void Fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (!g_state.ready || !g_state.backbuffer) return;
    if (x >= g_state.width || y >= g_state.height) return;

    w = MinU32(w, g_state.width - x);
    h = MinU32(h, g_state.height - y);
    color |= 0xFF000000u;           // only AddSurface leaves anything transparent

    for (uint32_t row = 0; row < h; ++row) {
        uint32_t* dst = g_state.backbuffer + (y + row) * g_state.width + x;
        for (uint32_t col = 0; col < w; ++col) {
            dst[col] = color;
        }
    }
}

void Blit(uint32_t src_x,
          uint32_t src_y,
          uint32_t dst_x,
          uint32_t dst_y,
          uint32_t w,
          uint32_t h) {
    if (!g_state.ready || !g_state.backbuffer) return;
    if (src_x >= g_state.width || src_y >= g_state.height) return;
    if (dst_x >= g_state.width || dst_y >= g_state.height) return;

    const uint32_t copy_w = MinU32(w, MinU32(g_state.width - src_x, g_state.width - dst_x));
    const uint32_t copy_h = MinU32(h, MinU32(g_state.height - src_y, g_state.height - dst_y));
    if (copy_w == 0 || copy_h == 0) return;

    if (dst_y > src_y) {
        for (uint32_t row = copy_h; row > 0; --row) {
            uint32_t* dst = g_state.backbuffer + (dst_y + row - 1u) * g_state.width + dst_x;
            uint32_t* src = g_state.backbuffer + (src_y + row - 1u) * g_state.width + src_x;
            kos::lib::String::memmove(dst, src, copy_w * 4u);
        }
    } else {
        for (uint32_t row = 0; row < copy_h; ++row) {
            uint32_t* dst = g_state.backbuffer + (dst_y + row) * g_state.width + dst_x;
            uint32_t* src = g_state.backbuffer + (src_y + row) * g_state.width + src_x;
            kos::lib::String::memmove(dst, src, copy_w * 4u);
        }
    }
}

void Upload(const uint32_t* src,
            uint32_t src_width,
            uint32_t src_height,
            uint32_t src_pitch_pixels,
            uint32_t dst_x,
            uint32_t dst_y) {
    if (!g_state.ready || !g_state.backbuffer || !src) return;
    if (dst_x >= g_state.width || dst_y >= g_state.height) return;

    const uint32_t copy_w = MinU32(src_width, g_state.width - dst_x);
    const uint32_t copy_h = MinU32(src_height, g_state.height - dst_y);
    for (uint32_t row = 0; row < copy_h; ++row) {
        uint32_t* dst = g_state.backbuffer + (dst_y + row) * g_state.width + dst_x;
        const uint32_t* src_row = src + row * src_pitch_pixels;
        kos::lib::String::memmove(dst, src_row, copy_w * 4u);
    }
}

// GPU path: the device does not track framebuffer writes, so only rows that
// differ from what is already in VRAM are copied, and each run of changed
// rows is reported with one UPDATE rectangle. A static screen costs no VRAM
// writes and no host refresh at all.
KOS_IN_ONE_PAGE(1024)
static void PresentDirtyToDevice() {
    constexpr uint32_t kMaxUpdatesPerFrame = 24;
    const uint32_t width = g_state.width;
    uint32_t updates = 0;
    bool inBand = false;
    uint32_t bandY = 0, bandX1 = 0, bandX2 = 0;
    bool overflow = false;
    uint32_t allX1 = width, allX2 = 0, allY1 = g_state.height, allY2 = 0;

    auto flushBand = [&](uint32_t endY) {
        if (!inBand) return;
        inBand = false;
        if (updates < kMaxUpdatesPerFrame) {
            kos::drivers::gpu::vmsvga::UpdateRect(bandX1, bandY, bandX2 - bandX1, endY - bandY);
            ++updates;
        } else {
            overflow = true;
        }
    };

    for (uint32_t y = 0; y < g_state.height; ++y) {
        const uint32_t* src = g_state.backbuffer + y * width;
        uint32_t* dst = (uint32_t*)(g_state.framebuffer_base + y * g_state.pitch_bytes);
        uint32_t x1 = 0;
        while (x1 < width && src[x1] == dst[x1]) ++x1;
        if (x1 == width) {
            flushBand(y);
            continue;
        }
        uint32_t x2 = width;
        while (x2 > x1 && src[x2 - 1] == dst[x2 - 1]) --x2;
        kos::lib::String::memmove(dst + x1, src + x1, (x2 - x1) * 4u);

        if (!inBand) {
            inBand = true;
            bandY = y; bandX1 = x1; bandX2 = x2;
        } else {
            if (x1 < bandX1) bandX1 = x1;
            if (x2 > bandX2) bandX2 = x2;
        }
        if (x1 < allX1) allX1 = x1;
        if (x2 > allX2) allX2 = x2;
        if (y < allY1) allY1 = y;
        if (y + 1 > allY2) allY2 = y + 1;
    }
    flushBand(g_state.height);

    // Too many separate bands: one bounding UPDATE covers the remainder.
    if (overflow && allX2 > allX1 && allY2 > allY1) {
        kos::drivers::gpu::vmsvga::UpdateRect(allX1, allY1, allX2 - allX1, allY2 - allY1);
        ++updates;
    }
    if (updates) kos::drivers::gpu::vmsvga::Flush();
}

void AddSurface(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t surface) {
    if (!g_state.ready || g_surface_count == display::kMaxSurfaces) return;
    g_surfaces[g_surface_count++] = { x, y, w, h, surface };
}

void ClearSurfaces() { g_surface_count = 0; }

bool Refresh() {
    return !g_state.ready || display::Refresh(g_surfaces, g_surface_count);
}

KOS_IN_ONE_PAGE(512)
void Present() {
    if (!g_state.ready || !g_state.framebuffer_base || !g_state.backbuffer) return;

    if (display::Present(g_state.backbuffer, g_surfaces, g_surface_count)) return;

    if (g_state.gpu_backend && g_state.bpp == 32 && kos::drivers::gpu::vmsvga::IsReady()) {
        PresentDirtyToDevice();
        return;
    }

    if (g_state.bpp == 32) {
        for (uint32_t y = 0; y < g_state.height; ++y) {
            uint32_t* dst = (uint32_t*)(g_state.framebuffer_base + y * g_state.pitch_bytes);
            uint32_t* src = g_state.backbuffer + y * g_state.width;
            kos::lib::String::memmove(dst, src, g_state.width * 4u);
        }
    } else {
        for (uint32_t y = 0; y < g_state.height; ++y) {
            uint8_t* dst = g_state.framebuffer_base + y * g_state.pitch_bytes;
            uint32_t* src = g_state.backbuffer + y * g_state.width;
            for (uint32_t x = 0; x < g_state.width; ++x) {
                const uint32_t argb = src[x];
                dst[x * 3u + 0u] = (uint8_t)(argb & 0xFFu);
                dst[x * 3u + 1u] = (uint8_t)((argb >> 8) & 0xFFu);
                dst[x * 3u + 2u] = (uint8_t)((argb >> 16) & 0xFFu);
            }
        }
    }
}

} // namespace render
} // namespace gfx
} // namespace kos