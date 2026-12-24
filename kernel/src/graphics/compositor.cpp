#include <graphics/compositor.hpp>
#include <common/hot.hpp>
#include <graphics/framebuffer.hpp>
#include <console/logger.hpp>
#include <lib/string.hpp>
#include <memory/paging.hpp>
#include <memory/memory.hpp>
#include <memory/heap.hpp>
#include <ui/input.hpp>
#include <ui/framework.hpp>
#include <ui/theme.hpp>
#include <ui/cursor.hpp>
#include <graphics/font8x8_basic.hpp>
#include <graphics/gpu_accel.hpp>
#include <graphics/render_backend.hpp>
#include <drivers/gpu/vmsvga.hpp>
#include <drivers/gpu/virtio_display.hpp>
#include <drivers/mouse/mouse_stats.hpp>

using namespace kos::gfx;
using namespace kos::lib;

namespace kos { namespace gfx {

bool Compositor::s_ready = false;
bool Compositor::s_gpu_backend = false;
uint32_t Compositor::s_pitchBytes = 0;
uint32_t Compositor::s_width = 0;
uint32_t Compositor::s_height = 0;
static uint8_t* s_fbBase = nullptr; // mapped framebuffer base (virtual)
static bool s_clip_enabled = false;
static Rect s_clip_rect = {0, 0, 0, 0};

static inline uint32_t clampU32(uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : (v > hi ? hi : v); }

static inline uint32_t* BackbufferPixels() {
    return kos::gfx::render::GetBackbuffer().pixels;
}

bool Compositor::Initialize() {
    if (!gfx::IsAvailable()) return false;
    gpu::ProbePCI();
    const auto& fb = gfx::GetInfo();
    if (fb.type != 1 || (fb.bpp != 32 && fb.bpp != 24)) return false;
    s_width = fb.width; s_height = fb.height; s_pitchBytes = fb.pitch;
    uint32_t fbPhys = (uint32_t)fb.addr;
    // Accelerated presentation needs a 32bpp mode (the only depth QEMU's
    // VMware SVGA supports). On failure the device stays in VBE mode and the
    // CPU path below keeps working unchanged.
    s_gpu_backend = false;
    if (fb.bpp == 32 && gpu::InitializeBackend(s_width, s_height)) {
        s_gpu_backend = true;
        fbPhys = kos::drivers::gpu::vmsvga::FramebufferPhys();
        s_pitchBytes = kos::drivers::gpu::vmsvga::Pitch();
    }
    // Map framebuffer if it's not identity-mapped (< 64 MiB)
    const uint32_t ID_MAP_END = 64 * 1024 * 1024;
    uint32_t fbBytes = s_height * s_pitchBytes;
    // round up to page size
    uint32_t mapSize = (fbBytes + 4095) & ~4095u;
    if (fbPhys < ID_MAP_END) {
        s_fbBase = (uint8_t*)fbPhys;
    } else {
        // Map to a fixed virtual address range
        const uint32_t VIRT_FB_BASE = 0x10000000u; // 256 MiB
        kos::memory::Paging::MapRange((virt_addr_t)VIRT_FB_BASE,
                      (phys_addr_t)fbPhys,
                                      mapSize,
                                      kos::memory::Paging::Present |
                                      kos::memory::Paging::RW |
                                      kos::memory::Paging::WriteThrough |
                                      kos::memory::Paging::CacheDisable);
        const uint32_t expect = fbPhys & 0xFFFFF000u;
        const uint32_t got = ((uint32_t)kos::memory::Paging::GetPhys((virt_addr_t)VIRT_FB_BASE)) & 0xFFFFF000u;
        if (got != expect) {
            kos::console::Logger::Log("[COMPOSITOR] framebuffer map verify failed");
            return false;
        }
        s_fbBase = (uint8_t*)VIRT_FB_BASE;
    }
    if (!kos::gfx::render::Initialize(s_width, s_height, s_pitchBytes, fb.bpp, s_fbBase, s_gpu_backend)) {
        kos::console::Logger::Log("[COMPOSITOR] render backend init failed");
        s_ready = false;
        return false;
    }

    s_ready = true;
    // A virtio-gpu with 3D that is the display KOs booted on draws the
    // desktop itself (#52)
    if (gpu::Enabled()) {
        uint32_t img[kos::ui::kCursorImageW * kos::ui::kCursorImageH];
        uint32_t hotX = 0, hotY = 0;
        kos::ui::BuildCursorImage(img, hotX, hotY);
        if (s_gpu_backend ? gpu::InstallHardwareCursor(img, kos::ui::kCursorImageW, kos::ui::kCursorImageH, hotX, hotY)
                          : kos::drivers::gpu::virtio_display::Open(s_width, s_height, (uint32_t)fb.addr, img,
                                kos::ui::kCursorImageW, kos::ui::kCursorImageH, hotX, hotY)) {
            int mx = 0, my = 0; uint8_t mb = 0;
            kos::ui::GetMouseState(mx, my, mb);
            gpu::MoveHardwareCursor(mx, my);
        }
    }
    // Basic diagnostics
    kos::console::Logger::Log("[COMPOSITOR] initialized");
    kos::console::Logger::LogKV("[COMPOSITOR] backend", BackendName());
    return true;
}

void Compositor::Shutdown() {
    s_ready = false;
    s_gpu_backend = false;
    kos::gfx::render::Shutdown();
}

bool Compositor::IsUsingGpuBackend() { return s_gpu_backend; }

const char* Compositor::BackendName() {
    if (kos::drivers::gpu::virtio_display::Active()) return "virtio-gpu (virgl)";
    return s_gpu_backend ? gpu::ActiveBackendName() : "cpu";
}

void Compositor::BeginFrame(uint32_t wallpaper) {
    if (!s_ready) return;
    s_clip_enabled = false;
    kos::gfx::render::ClearSurfaces();
    kos::gfx::render::Fill(0, 0, s_width, s_height, wallpaper);
}

// Intersect a rectangle with the screen and, when enabled, the active clip
// rectangle. Returns false when nothing remains to draw.
static bool clipToTarget(uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h,
                         uint32_t screenW, uint32_t screenH) {
    if (w == 0 || h == 0 || x >= screenW || y >= screenH) return false;
    uint32_t x2 = (w > screenW - x) ? screenW : x + w;
    uint32_t y2 = (h > screenH - y) ? screenH : y + h;
    if (s_clip_enabled) {
        const uint32_t cx2 = s_clip_rect.x + s_clip_rect.w;
        const uint32_t cy2 = s_clip_rect.y + s_clip_rect.h;
        if (x < s_clip_rect.x) x = s_clip_rect.x;
        if (y < s_clip_rect.y) y = s_clip_rect.y;
        if (x2 > cx2) x2 = cx2;
        if (y2 > cy2) y2 = cy2;
    }
    if (x2 <= x || y2 <= y) return false;
    w = x2 - x;
    h = y2 - y;
    return true;
}

static inline uint32_t lerpColor(uint32_t a, uint32_t b, uint32_t t, uint32_t max) {
    if (max == 0) return a;
    const uint32_t inv = max - t;
    const uint32_t r = (((a >> 16) & 0xFFu) * inv + ((b >> 16) & 0xFFu) * t) / max;
    const uint32_t g = (((a >> 8) & 0xFFu) * inv + ((b >> 8) & 0xFFu) * t) / max;
    const uint32_t bl = ((a & 0xFFu) * inv + (b & 0xFFu) * t) / max;
    return 0xFF000000u | (r << 16) | (g << 8) | bl;
}

// Black over it. A transparent pixel (over a surface) becomes as much less so
static inline uint32_t darkenColor(uint32_t c, uint32_t amount) {
    const uint32_t keep = 256u - (amount > 255u ? 255u : amount);
    const uint32_t r = (((c >> 16) & 0xFFu) * keep) >> 8;
    const uint32_t g = (((c >> 8) & 0xFFu) * keep) >> 8;
    const uint32_t b = ((c & 0xFFu) * keep) >> 8;
    const uint32_t a = 255u - (((255u - (c >> 24)) * keep) >> 8);
    return (a << 24) | (r << 16) | (g << 8) | b;
}

void Compositor::DrawImage(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           const uint32_t* pixels, uint32_t pitchPixels) {
    if (!s_ready || !pixels || pitchPixels < w) return;
    uint32_t cx = x, cy = y, cw = w, ch = h;
    if (!clipToTarget(cx, cy, cw, ch, s_width, s_height)) return;
    const uint32_t* src = pixels + (cy - y) * pitchPixels + (cx - x);
    kos::gfx::render::Upload(src, cw, ch, pitchPixels, cx, cy);
}

void Compositor::DrawSurface(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t surface) {
    if (!s_ready) return;
    uint32_t cx = x, cy = y, cw = w, ch = h;
    if (!clipToTarget(cx, cy, cw, ch, s_width, s_height)) return;
    if (!kos::drivers::gpu::virtio_display::Active()) {
        kos::gfx::render::Fill(cx, cy, cw, ch, 0);
        return;
    }
    kos::gfx::render::AddSurface(x, y, w, h, surface);
    uint32_t* bb = BackbufferPixels();
    for (uint32_t j = 0; j < ch; ++j)
        for (uint32_t i = 0; i < cw; ++i) bb[(cy + j) * s_width + cx + i] = 0;
}

void Compositor::SurfaceChanged() { kos::drivers::gpu::virtio_display::SurfaceChanged(); }

void Compositor::RefreshSurfaces() {
    if (s_ready && !kos::gfx::render::Refresh()) kos::ui::RequestRedraw();
}

void Compositor::FillGradientV(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t top, uint32_t bottom) {
    if (!s_ready || h == 0) return;
    const uint32_t span = (h > 1) ? h - 1 : 1;
    for (uint32_t j = 0; j < h; ++j) {
        FillRect(x, y + j, w, 1, lerpColor(top, bottom, j, span));
    }
}

KOS_IN_ONE_PAGE(512)
void Compositor::DarkenRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t amount) {
    if (!s_ready || amount == 0) return;
    if (!clipToTarget(x, y, w, h, s_width, s_height)) return;
    uint32_t* bb = BackbufferPixels();
    if (!bb) return;
    for (uint32_t j = 0; j < h; ++j) {
        uint32_t* row = bb + (y + j) * s_width + x;
        for (uint32_t i = 0; i < w; ++i) row[i] = darkenColor(row[i], amount);
    }
}

void Compositor::DrawDropShadow(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!s_ready || w < 8 || h < 8) return;
    // Concentric 1px strips that fade out; the corner pixel of each layer
    // belongs to its right-hand column so the diagonal has no gaps.
    static const uint8_t kFade[] = {72, 52, 36, 22, 12, 5};
    constexpr uint32_t kInset = 4;
    for (uint32_t i = 0; i < sizeof(kFade); ++i) {
        DarkenRect(x + w + i, y + kInset + i, 1, h - kInset + 1, kFade[i]);
        DarkenRect(x + kInset + i, y + h + i, w - kInset, 1, kFade[i]);
    }
}

// Filled 10px circle used for the window control buttons, centered in a
// (btnW x btnH) cell. `glyph`: 0 = minimize, 1 = maximize, 2 = close.
static void drawControlButton(uint32_t bx, uint32_t by, uint32_t btnW, uint32_t btnH,
                              uint32_t color, int glyph, bool showGlyph) {
    static const uint8_t kSpan[10] = {4, 6, 8, 10, 10, 10, 10, 8, 6, 4};
    if (btnH < 10 || btnW < 10) return;
    const uint32_t ox = bx + (btnW - 10) / 2;
    const uint32_t oy = by + (btnH - 10) / 2;
    for (uint32_t r = 0; r < 10; ++r) {
        const uint32_t span = kSpan[r];
        Compositor::FillRect(ox + (10 - span) / 2, oy + r, span, 1, color);
    }
    if (!showGlyph) return;
    const uint32_t ink = darkenColor(color, 150);
    const uint32_t gx = ox + 3, gy = oy + 3; // 4x4 glyph area
    if (glyph == 0) {
        Compositor::FillRect(gx, gy + 2, 4, 1, ink);
    } else if (glyph == 1) {
        Compositor::FillRect(gx, gy + 1, 4, 2, ink);
        Compositor::FillRect(gx + 1, gy, 2, 4, ink);
    } else {
        for (uint32_t k = 0; k < 4; ++k) {
            Compositor::FillRect(gx + k, gy + k, 1, 1, ink);
            Compositor::FillRect(gx + 3 - k, gy + k, 1, 1, ink);
        }
    }
}

// Source-over tint, including transparent pixels over GPU surfaces.
KOS_IN_ONE_PAGE(1024)
static void BlendBody(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      uint32_t width, uint32_t height, uint32_t color, uint8_t opacity) {
    if (!opacity || !clipToTarget(x, y, w, h, width, height)) return;
    auto* bb = BackbufferPixels();
    if (!bb) return;
    for (uint32_t row = y; row < y + h; ++row) {
        for (uint32_t col = x; col < x + w; ++col) {
            uint32_t& dst = bb[row * width + col];
            const auto backgroundAlpha = dst >> 24;
            if (backgroundAlpha == 255) {
                uint32_t argb = 0xFF000000u;
                for (unsigned shift = 0; shift < 24; shift += 8) {
                    const uint32_t old = (dst >> shift) & 255u, next = (color >> shift) & 255u;
                    argb |= ((next * opacity + old * (255u - opacity) + 127u) / 255u) << shift;
                }
                dst = argb;
                continue;
            }
            if (!backgroundAlpha) {
                dst = (uint32_t(opacity) << 24) | (color & 0xFFFFFFu);
                continue;
            }
            const uint32_t oldWeight = (backgroundAlpha * (255u - opacity) + 127u) / 255u;
            const uint32_t alpha = opacity + oldWeight;
            uint32_t argb = alpha << 24;
            for (unsigned shift = 0; shift < 24; shift += 8) {
                const uint32_t old = (dst >> shift) & 255u, next = (color >> shift) & 255u;
                argb |= ((next * opacity + old * oldWeight + alpha / 2) / alpha) << shift;
            }
            dst = argb;
        }
    }
}

void Compositor::DrawWindow(const WindowDesc& win, bool focused, uint8_t bodyOpacity, uint32_t titleInset) {
    if (!s_ready) return;
    // Clamp to screen
    uint32_t x = win.x, y = win.y, w = win.w, h = win.h;
    if (x >= s_width || y >= s_height) return;
    if (x + w > s_width) w = s_width - x;
    if (y + h > s_height) h = s_height - y;
    if (w < 2 || h < 2) return;

    using namespace kos::ui;
    const uint32_t th = (h < TitleBarHeight()) ? h : TitleBarHeight();

    DrawDropShadow(x, y, w, h);

    // Client body
    if (h > th) {
        if (bodyOpacity == 255) FillRect(x, y + th, w, h - th, win.bg);
        else BlendBody(x, y + th, w, h - th, s_width, s_height, win.bg, bodyOpacity);
    }

    // Title bar
    if (focused) {
        FillGradientV(x, y, w, th, theme::kTitleActiveTop, theme::kTitleActiveBottom);
    } else {
        FillRect(x, y, w, th, theme::kTitleInactive);
    }
    if (h > th) FillRect(x, y + th - 1, w, 1, theme::kTitleSeparator);

    // 1px frame
    const uint32_t frame = focused ? theme::kFrameActive : theme::kFrameInactive;
    FillRect(x, y, w, 1, frame);
    FillRect(x, y + h - 1, w, 1, frame);
    FillRect(x, y, 1, h, frame);
    FillRect(x + w - 1, y, 1, h, frame);

    // Control buttons share geometry with ui::GetStandardButtonRects for hit-testing.
    Rect rMin, rMax, rClose;
    WindowDesc clamped = win; clamped.w = w; clamped.h = h;
    GetStandardButtonRects(clamped, rMin, rMax, rClose);
    drawControlButton(rMin.x, rMin.y, rMin.w, rMin.h, focused ? theme::kBtnMinimize : theme::kBtnInactive, 0, focused);
    drawControlButton(rMax.x, rMax.y, rMax.w, rMax.h, focused ? theme::kBtnMaximize : theme::kBtnInactive, 1, focused);
    drawControlButton(rClose.x, rClose.y, rClose.w, rClose.h, focused ? theme::kBtnClose : theme::kBtnInactive, 2, focused);

    // Title text, truncated before the buttons.
    if (win.title && th >= 10) {
        const uint32_t padX = 8 + titleInset;
        const uint32_t textRight = (rMin.x > x + padX + 4) ? rMin.x - 4 : x + padX;
        const uint32_t maxChars = (textRight - (x + padX)) / 8;
        const uint32_t ty = y + (th - 8) / 2;
        const uint32_t fg = focused ? theme::kTitleTextActive : theme::kTitleTextInactive;
        for (uint32_t i = 0; win.title[i] && i < maxChars; ++i) {
            char ch = win.title[i];
            if (ch < 32 || ch > 127) ch = '?';
            DrawGlyph8x8(x + padX + i * 8, ty, kFont8x8Basic[ch - 32], fg, 0);
        }
    }
}

void Compositor::EndFrame() {
    if (!s_ready) return;
    kos::gfx::render::Present();
}

KOS_IN_ONE_PAGE(512)
void Compositor::DrawGlyph8x8(uint32_t x, uint32_t y, const uint8_t glyph[8], uint32_t fgARGB, uint32_t bgARGB) {
    if (!s_ready || !glyph) return;
    uint32_t cx = x, cy = y, cw = 8, ch = 8;
    if (!clipToTarget(cx, cy, cw, ch, s_width, s_height)) return;
    uint32_t* bb = BackbufferPixels();
    if (!bb) return;
    const bool opaqueBg = (bgARGB >> 24) != 0;
    fgARGB |= 0xFF000000u;
    bgARGB |= 0xFF000000u;
    for (uint32_t py = cy; py < cy + ch; ++py) {
        const uint8_t bits = glyph[py - y];
        uint32_t* row = bb + py * s_width;
        for (uint32_t px = cx; px < cx + cw; ++px) {
            // Many 8x8 public-domain fonts encode leftmost pixel in bit0 (LSB-left).
            if (bits & (0x01u << (px - x))) row[px] = fgARGB;
            else if (opaqueBg) row[px] = bgARGB;
        }
    }
}

void Compositor::FillRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (!s_ready) return;
    if (!clipToTarget(x, y, w, h, s_width, s_height)) return;
    kos::gfx::render::Fill(x, y, w, h, color);
}

void Compositor::SetClipRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!s_ready || w == 0 || h == 0) {
        s_clip_enabled = false;
        return;
    }
    if (x >= s_width || y >= s_height) {
        s_clip_enabled = false;
        return;
    }
    if (x + w > s_width) w = s_width - x;
    if (y + h > s_height) h = s_height - y;
    s_clip_rect.x = x;
    s_clip_rect.y = y;
    s_clip_rect.w = w;
    s_clip_rect.h = h;
    s_clip_enabled = true;
}

void Compositor::ClearClipRect() {
    s_clip_enabled = false;
}

}}
