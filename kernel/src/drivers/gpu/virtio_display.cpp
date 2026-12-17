// The desktop drawn by the virtio-gpu (#52): see
// include/drivers/gpu/virtio_display.hpp.

#include <drivers/gpu/virtio_display.hpp>
#include <drivers/gpu/gfx3d_device.hpp>
#include <drivers/gpu/virgl_present.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>
#include <lib/string.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_display {

namespace {

using namespace kos::drivers::gpu::virtio_gpu;
using kos::console::Logger;

constexpr uint32_t kScanout = 0;
constexpr uint32_t kMaxBands = 12;      // parts sent per frame
constexpr uint32_t kBandGap = 8;        // equal rows between two that are sent as one

Presenter g_presenter;                  // under the 3D lock, but for Desktop()
volatile bool g_active = false;
volatile bool g_changed = false;        // a surface has a new frame
volatile int32_t g_cursor_x = 0, g_cursor_y = 0;
int32_t g_hot_x = 0, g_hot_y = 0, g_cursor_w = 0, g_cursor_h = 0;
int32_t g_drawn_x = 0, g_drawn_y = 0;   // where the pointer was drawn last
Stats g_stats = { 0, 0, 0, 0, "not started" };

struct Box {                            // x2, y2: past the end
    int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    bool Empty() const { return x1 >= x2 || y1 >= y2; }
    void Add(int32_t ax1, int32_t ay1, int32_t ax2, int32_t ay2) {
        if (ax1 < 0) ax1 = 0;
        if (ay1 < 0) ay1 = 0;
        if (ax2 > (int32_t)g_presenter.Width()) ax2 = (int32_t)g_presenter.Width();
        if (ay2 > (int32_t)g_presenter.Height()) ay2 = (int32_t)g_presenter.Height();
        if (ax1 >= ax2 || ay1 >= ay2) return;
        if (Empty()) { x1 = ax1; y1 = ay1; x2 = ax2; y2 = ay2; return; }
        if (ax1 < x1) x1 = ax1;
        if (ay1 < y1) y1 = ay1;
        if (ax2 > x2) x2 = ax2;
        if (ay2 > y2) y2 = ay2;
    }
    Region Part() const { return { (uint32_t)x1, (uint32_t)y1, (uint32_t)(x2 - x1), (uint32_t)(y2 - y1) }; }
};

// The device is reset: the screen is the framebuffer again. A device that
// refuses to draw the desktop is not trusted with the programs' frames
bool Stop(Gpu3dResult r, const char* step) {
    static char why[80];
    kos::sys::snprintf(why, sizeof why, "the desktop was not drawn (%s: %s)", step, Gpu3dResultName(r));
    g_active = false;
    g_stats.why = why;
    Logger::LogKV("virtio-gpu: display given back to the CPU", why);
    VirtioGpuDriver::Abandon(why);
    VirtioGpuDriver::With3d([](Gpu3d&, void*) { g_presenter = Presenter(); return Gpu3dResult::Ok; }, nullptr);
    return false;
}

struct Work { const Surface* surfaces; uint32_t count; int32_t x, y; Region part; };

// Draws and shows: in two steps, interrupts come in between
bool Draw(const Surface* surfaces, uint32_t count, Box damage) {
    Work w = { surfaces, count, g_cursor_x, g_cursor_y, {} };
    for (uint32_t i = 0; i < count; ++i)
        damage.Add((int32_t)surfaces[i].x, (int32_t)surfaces[i].y,
                   (int32_t)(surfaces[i].x + surfaces[i].w), (int32_t)(surfaces[i].y + surfaces[i].h));
    auto pointer = [&](int32_t x, int32_t y) {
        damage.Add(x - g_hot_x, y - g_hot_y, x - g_hot_x + g_cursor_w, y - g_hot_y + g_cursor_h);
    };
    pointer(g_drawn_x, g_drawn_y);
    pointer(w.x, w.y);
    g_drawn_x = w.x;
    g_drawn_y = w.y;
    Gpu3dResult r = VirtioGpuDriver::With3d([](Gpu3d& g, void* a) {
        const Work& k = *(const Work*)a;
        Layer layers[kMaxSurfaces];
        // The frames are looked up and used under one lock: a program cannot
        // free one, or draw over it, before these commands are sent
        for (uint32_t i = 0; i < k.count; ++i) {
            const Surface& s = k.surfaces[i];
            layers[i] = { (int32_t)s.x, (int32_t)s.y, s.w, s.h, gfx3d_device::FrontLocked(s.handle) };
        }
        return g_presenter.Compose(g, layers, k.count, k.x - g_hot_x, k.y - g_hot_y);
    }, &w);
    if (r != Gpu3dResult::Ok) return Stop(r, "draw");
    ++g_stats.frames;
    if (damage.Empty()) return true;
    w.part = damage.Part();
    r = VirtioGpuDriver::With3d([](Gpu3d& g, void* a) { return g_presenter.Show(g, ((Work*)a)->part); }, &w);
    return r == Gpu3dResult::Ok || Stop(r, "show");
}

// Copies the rows that differ to the texture's memory and says where
uint32_t Changed(const uint32_t* pixels, Box* bands) {
    const uint32_t width = g_presenter.Width(), height = g_presenter.Height();
    uint32_t n = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t* from = pixels + y * width;
        uint32_t* to = g_presenter.Desktop() + y * width;
        uint32_t x1 = 0, x2 = width;
        while (x1 < width && from[x1] == to[x1]) ++x1;
        if (x1 == width) continue;
        while (from[x2 - 1] == to[x2 - 1]) --x2;
        kos::lib::String::memmove(to + x1, from + x1, (x2 - x1) * 4u);
        if (!n || (n < kMaxBands && y > (uint32_t)bands[n - 1].y2 + kBandGap)) ++n;
        bands[n - 1].Add((int32_t)x1, (int32_t)y, (int32_t)x2, (int32_t)y + 1);
    }
    return n;
}

} // namespace

bool Open(uint32_t width, uint32_t height, uint32_t framebuffer,
          const uint32_t* cursor, uint32_t cursor_w, uint32_t cursor_h, uint32_t hot_x, uint32_t hot_y) {
    if (g_active) return true;
    if (!VirtioGpuDriver::ReadyScene()) { g_stats.why = "no 3D"; return false; }
    if (!VirtioGpuDriver::OwnsFramebuffer(framebuffer)) {
        g_stats.why = "another device is the display";
        Logger::LogKV("virtio-gpu: does not draw the desktop", g_stats.why);
        return false;
    }
    struct Args { uint32_t w, h; const uint32_t* cursor; uint32_t cw, ch; } a = { width, height, cursor, cursor_w, cursor_h };
    const Gpu3dResult r = VirtioGpuDriver::With3d([](Gpu3d& g, void* p) {
        const Args& o = *(const Args*)p;
        return g_presenter.Open(g, o.w, o.h, kScanout, o.cursor, o.cw, o.ch);
    }, &a);
    char line[120];
    if (r != Gpu3dResult::Ok) {
        // The screen was not taken yet, unless that was the step that failed
        const char* step = g_presenter.FailedStep() ? g_presenter.FailedStep() : "?";
        if (kos::lib::String::strcmp(step, "scanout") == 0) return Stop(r, step);
        static char why[80];
        kos::sys::snprintf(why, sizeof why, "%s at %s", Gpu3dResultName(r), step);
        g_stats.why = why;
        Logger::LogKV("virtio-gpu: does not draw the desktop", why);
        return false;
    }
    g_cursor_w = (int32_t)cursor_w;
    g_cursor_h = (int32_t)cursor_h;
    g_hot_x = (int32_t)hot_x;
    g_hot_y = (int32_t)hot_y;
    g_stats.why = nullptr;
    g_active = true;
    kos::sys::snprintf(line, sizeof line, "%ux%u, scanout %u; 3D windows are shown without a copy", width, height, kScanout);
    Logger::LogKV("virtio-gpu: draws the desktop", line);
    return true;
}

bool Active() { return g_active; }

bool Present(const uint32_t* pixels, const Surface* surfaces, uint32_t count) {
    if (!g_active) return false;
    Box bands[kMaxBands];
    const uint32_t n = Changed(pixels, bands);
    if (!n) return Refresh(surfaces, count);
    g_changed = false;                  // before the frames are looked up
    Box damage;
    for (uint32_t i = 0; i < n; ++i) {
        Region part = bands[i].Part();
        const Gpu3dResult r = VirtioGpuDriver::With3d([](Gpu3d& g, void* a) {
            return g_presenter.Upload(g, *(const Region*)a);
        }, &part);
        if (r != Gpu3dResult::Ok) return Stop(r, "upload");
        ++g_stats.uploads;
        g_stats.upload_kib += part.w * part.h / 256;
        damage.Add(bands[i].x1, bands[i].y1, bands[i].x2, bands[i].y2);
    }
    return Draw(surfaces, count, damage);
}

bool Refresh(const Surface* surfaces, uint32_t count) {
    if (!g_active) return true;         // nothing to do here: Present draws it all
    const bool frames = g_changed && count;
    g_changed = false;
    if (!frames && g_cursor_x == g_drawn_x && g_cursor_y == g_drawn_y) return true;
    ++g_stats.refreshes;
    return Draw(surfaces, count, Box());
}

void SurfaceChanged() { g_changed = true; }

void MoveCursor(int32_t x, int32_t y) {
    g_cursor_x = x;
    g_cursor_y = y;
}

uint32_t ContextLocked() { return g_active ? g_presenter.Context() : 0; }

Stats GetStats() { return g_stats; }

}}}} // namespace kos::drivers::gpu::virtio_display
