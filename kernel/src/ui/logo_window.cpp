// The KOs logo in a window (see include/ui/logo_window.hpp)
#include <ui/logo_window.hpp>
#include <ui/component.hpp>
#include <ui/framework.hpp>
#include <ui/window_registry.hpp>
#include <console/logo.hpp>
#include <graphics/compositor.hpp>
#include <graphics/framebuffer.hpp>
#include <kernel/globals.hpp>

using namespace kos::common;
using kos::gfx::Compositor;

namespace kos { namespace ui { namespace logowin {

namespace {

constexpr uint32_t kPad = 12;      // around the picture, in its own colour

const uint32_t* g_pixels = nullptr;
uint32_t g_w = 0, g_h = 0;
uint32_t g_window = 0;
volatile bool g_open_request = false;

class LogoComponent : public IUIComponent {
public:
    uint32_t GetWindowId() const override { return window_; }
    const char* GetName() const override { return "Logo"; }
    bool OnInputEvent(const kos::input::InputEvent&) override { return false; }
    void Bind(uint32_t id) { window_ = id; }
    void Render() override {
        kos::gfx::WindowDesc d;
        if (!window_ || !GetWindowDesc(window_, d) || !g_pixels) return;
        const uint32_t tb = TitleBarHeight();
        const uint32_t cx = d.x + 1, cy = d.y + tb + 1;
        const uint32_t cw = d.w > 2 ? d.w - 2 : 0, ch = d.h > tb + 2 ? d.h - tb - 2 : 0;
        Compositor::FillRect(cx, cy, cw, ch, kos::console::LogoBackground());
        if (cw < g_w || ch < g_h) return;
        Compositor::DrawImage(cx + (cw - g_w) / 2, cy + (ch - g_h) / 2, g_w, g_h, g_pixels, g_w);
    }
private:
    uint32_t window_ = 0;
};

LogoComponent g_component;

}  // namespace

bool Open() {
    if (kos::g_display_mode != kos::kernel::DisplayMode::Graphics || !kos::gfx::IsAvailable()) return false;
    uint32_t w = 0, h = 0;
    const uint32_t* pixels = kos::console::LogoImage(w, h);
    g_w = w;
    g_h = h;
    g_pixels = pixels;
    g_open_request = true;
    RequestRedraw();
    return true;
}

void Service() {
    if (!g_open_request) return;
    g_open_request = false;
    const uint32_t focused = GetFocusedWindow();
    kos::gfx::WindowDesc d;
    if (g_window == 0 || !GetWindowDesc(g_window, d)) {
        WindowRegistry& reg = WindowRegistry::Instance();
        if (g_window) (void)reg.UnregisterComponent(g_window);
        const uint32_t w = g_w + 2 * kPad + 2, h = g_h + 2 * kPad + TitleBarHeight() + 2;
        const auto& fb = kos::gfx::GetInfo();
        const uint32_t x = fb.width > w ? (fb.width - w) / 2 : 0;
        const uint32_t y = fb.height > h + 40 ? (fb.height - h) / 2 : 0;
        g_window = CreateWindowEx(x, y, w, h, kos::console::LogoBackground(), "KOs",
                                  WindowRole::Normal, WF_Minimizable | WF_Closable);
        if (!g_window) return;
        g_component.Bind(g_window);
        (void)reg.RegisterComponent(&g_component, g_window);
        (void)SetWindowComponent(g_window, &g_component);
    } else {
        if (GetWindowState(g_window) == WindowState::Minimized) RestoreWindow(g_window);
        BringToFront(g_window);
    }
    // The keyboard stays with the terminal that asked
    if (focused && focused != g_window) SetFocusedWindow(focused);
    InvalidateWindow(g_window);
}

}}}
