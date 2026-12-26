#include <kernel/globals.hpp>
#include <graphics/framebuffer.hpp>
#include <ui/input.hpp>

// Provide a small MouseEventHandler implementation that forwards to UI when graphics available
class MouseToUI : public kos::drivers::mouse::MouseEventHandler {
public:
    virtual void OnActivate() override {}
    virtual void OnMouseMove(int xoffset, int yoffset) override {
        if (!kos::gfx::IsAvailable()) return;
        kos::ui::MouseMove(xoffset, yoffset);
        ++kos::g_mouse_ui_moves;
    }
    virtual void OnMouseAbsolute(int32_t x, int32_t y) override {
        if (!kos::gfx::IsAvailable()) return;
        kos::ui::SetCursorPos(x, y);
        ++kos::g_mouse_ui_moves;
    }
    virtual void OnMouseDown(uint8_t button) override {
        if (!kos::gfx::IsAvailable()) return;
        kos::ui::MouseButtonDown(button);
        ++kos::g_mouse_ui_button_events;
    }
    virtual void OnMouseUp(uint8_t button) override {
        if (!kos::gfx::IsAvailable()) return;
        kos::ui::MouseButtonUp(button);
        ++kos::g_mouse_ui_button_events;
    }

};

static MouseToUI s_mouse_ui_handler;


namespace kos {
kos::drivers::mouse::MouseDriver* g_mouse_driver_ptr = nullptr;
kos::drivers::mouse::MouseEventHandler* g_mouse_ui_handler_ptr = &s_mouse_ui_handler;
kos::console::Shell* g_shell = nullptr;
kos::console::Shell g_shell_instance;
kos::common::uint8_t g_mouse_poll_mode = 1; // default poll mode (poll until first packet)
kos::kernel::DisplayMode g_display_mode = kos::kernel::DisplayMode::Graphics; // default display mode
drivers::keyboard::KeyboardDriver* g_keyboard_driver_ptr = nullptr; // set in InitDrivers
// Global keyboard handler override - when non-null, all keyboard events go here
drivers::keyboard::KeyboardEventHandler* g_keyboard_handler_override = nullptr;
// Input diagnostics
kos::common::uint8_t g_kbd_input_source = 0;
kos::common::uint8_t g_mouse_input_source = 0;
kos::common::uint32_t g_kbd_events = 0;
kos::common::uint32_t g_mouse_ui_moves = 0;
kos::common::uint32_t g_mouse_ui_button_events = 0;
bool g_kbd_poll_enabled = false; // Disabled until keyboard init complete
}

typedef void (*constructor)();
extern "C" constructor start_ctors;
extern "C" constructor end_ctors;
extern "C" void callConstructors()
{
    for(constructor* i = &start_ctors; i != &end_ctors; ++i)
        (*i)();
}
