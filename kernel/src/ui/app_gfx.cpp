#include <drivers/keyboard/keyboard_layout.hpp>
#include <memory/uaccess.hpp>
#include <kos/user_media.h>
#include <ui/input.hpp>
// Backend of the application graphics API (see include/ui/app_gfx.hpp).
//
// A fixed table of slots holds the windows programs open. Program threads
// (any CPU) and the window manager's thread share it under one spinlock;
// nothing slow happens while it is held. Each slot belongs to the address
// space (process) that opened it, and handles carry a generation number so a
// closed handle never names the next window put in the same slot.

#include <ui/app_gfx.hpp>
#include <input/event_queue.hpp>
#include <ui/component.hpp>
#include <ui/framework.hpp>
#include <ui/window_registry.hpp>
#include <graphics/compositor.hpp>
#include <graphics/framebuffer.hpp>
#include <memory/heap.hpp>
#include <memory/paging.hpp>
#include <process/cpu_telemetry.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <kernel/globals.hpp>
#include <console/logger.hpp>
#include <services/service_manager.hpp>
#include <net/netstack.hpp>

namespace kos { namespace ui { namespace appgfx {

namespace {

using kos::gfx::Compositor;
namespace smp = kos::arch::x86::smp;

// Desktop-wide: the window framework itself holds 16 windows, some of them
// the desktop's own.
constexpr uint32_t kMaxSlots = 8;
// How long Open waits for the window manager to create the window.
constexpr uint32_t kOpenWaitMs = 2000;
// Memory for window surfaces, all programs together. Each window holds two
// frames (front and back); 32 MiB is five full-size (1024x768) windows.
constexpr uint32_t kSurfaceBudget = 32u * 1024u * 1024u;
// Smallest kos_gfx_surface_t a program can pass (ABI version 1).
constexpr uint32_t kSurfaceV1Size = 28;
// Keys a window can hold down at once (more are still delivered, but a
// focus change cannot release them).
constexpr uint32_t kMaxDownKeys = 16;
// Scancodes waiting for the window manager (filled by the keyboard IRQ).
constexpr uint32_t kRawRing = 128;

enum class State : uint8_t {
    Free = 0,
    Reserved,  // being filled in by Open
    Pending,   // opened by the program, waiting for the window manager
    Open,      // has a desktop window
    Failed,    // the window manager could not create it; the opener frees it
    Closing,   // closed by the program or its exit; the window manager tears it down
};

class AppWindowComponent : public IUIComponent {
public:
    uint32_t slot = 0;
    uint32_t window = 0;
    uint32_t GetWindowId() const override { return window; }
    void Render() override;
    bool OnInputEvent(const kos::input::InputEvent& ev) override;
    bool OnCloseRequested() override;
    const char* GetName() const override { return "AppWindow"; }
};

struct Slot {
    State    state;
    uint32_t gen;          // bumped whenever the slot is taken or closed
    uint32_t owner_pd;     // address space of the process that opened it
    uint32_t owner_tid;    // thread that opened it
    uint32_t width, height;
    bool     maximized;    // KOS_GFX_WINDOW_MAXIMIZED: placed over the work area
    char     title[KOS_GFX_TITLE_MAX];
    // The desktop's copies of the window content, width x height, packed.
    // `front` is the last complete frame (what Render draws); Present copies
    // the next one into `back` and then swaps them, so a frame is never
    // shown half-copied and never changes once delivered.
    uint32_t* front;
    uint32_t* back;
    uint32_t  surface_bytes;   // both buffers, counted in g_surface_bytes
    bool      queued;
    bool      presenting;      // a Present is copying into `back`
    const uint32_t* drawing;   // buffer Render is reading, or null
    uint32_t  surface;         // shown instead of `front`: a 3D device's frame (#52), or 0
    uint32_t  frames;          // frames presented
    uint64_t  frame_at_us;     // when the last one was, while active; 0: not active
    uint32_t wm_window;    // framework window id, 0 until created
    // Events waiting for the program: a ring of KOS_GFX_EVENT_QUEUE.
    struct Queued { kos_gfx_event_t ev; uint32_t seq; };
    Queued   q[KOS_GFX_EVENT_QUEUE];
    uint32_t q_head, q_count;
    uint32_t dropped;      // KEY_DOWN events lost to a full queue, not yet reported
    // Keys this window got a KEY_DOWN for and no KEY_UP yet
    uint32_t down[kMaxDownKeys];
    uint32_t ndown;
    uint32_t abi;          // abi_version the program opened it with
    uint32_t mbuttons;     // mouse buttons down that started over the window
    int32_t  last_mx, last_my;   // last pointer position sent (MOVE filter)
    AppWindowComponent comp;
};

Slot g_slots[kMaxSlots];
smp::SpinLock g_lock;
uint32_t g_surface_bytes = 0;     // surface memory held by all windows
volatile uint32_t g_wm_tid = 0;   // the window manager's thread, once known
uint32_t g_seq = 0;               // order of events across windows

struct Locked {
    uint32_t flags;
    Locked() : flags(smp::SpinLockIrqSave(g_lock)) {}
    ~Locked() { smp::SpinUnlockIrqRestore(g_lock, flags); }
};

uint32_t current_tid() { return kos::process::SchedulerAPI::GetCurrentThreadId(); }

uint32_t current_pd() {
    auto* sch = kos::process::g_scheduler;
    auto* t = sch ? sch->GetCurrentTask() : nullptr;
    return t ? t->page_dir : 0;
}

bool graphics_desktop() {
    return kos::g_display_mode == kos::kernel::DisplayMode::Graphics && kos::gfx::IsAvailable();
}

// Handle: generation in the top 24 bits, slot + 1 in the low 8. Never 0.
kos_gfx_window_t make_handle(uint32_t slot, uint32_t gen) { return (gen << 8) | (slot + 1u); }

// Slot of a handle owned by the calling process, or -1 (KOS_GFX_E_HANDLE).
// Call with the lock held.
int32_t lookup(kos_gfx_window_t h, uint32_t pd) {
    const uint32_t idx = (h & 0xFFu);
    if (idx == 0 || idx > kMaxSlots) return -1;
    const Slot& s = g_slots[idx - 1];
    if (s.state != State::Pending && s.state != State::Open) return -1;
    if ((s.gen & 0x7FFFFFu) != (h >> 8) || s.owner_pd != pd) return -1;
    return (int32_t)(idx - 1);
}

void next_gen(Slot& s) {
    s.gen = (s.gen + 1u) & 0x7FFFFFu;
    if (s.gen == 0) s.gen = 1;
}

// The clock programs read with kos_uptime_ms() (calibrated TSC), so event
// times and timeouts agree with theirs; the timer tick count until it is set.
uint32_t now_ms() {
    const uint64_t us = kos::net::stack::NowUs();
    return us ? (uint32_t)(us / 1000u) : kos::services::ServiceManager::UptimeMs();
}

// ------------------------------------------------------------- event queues
// All with the lock held.

void q_append(Slot& s, const kos_gfx_event_t& ev) {
    Slot::Queued& e = s.q[(s.q_head + s.q_count) % KOS_GFX_EVENT_QUEUE];
    e.ev = ev;
    e.seq = ++g_seq;
    ++s.q_count;
}

// Queue an event for slot i. When the queue is full only KEY_DOWN events are
// lost (counted, then reported by an OVERFLOW event): a KEY_UP, FOCUS_* or
// CLOSE takes the place of the oldest queued KEY_DOWN instead, so a program
// never misses a release, a focus change or a close request.
void push_event(uint32_t i, uint32_t type, uint32_t key, uint32_t text, uint32_t mods,
                uint32_t flags, uint32_t time, uint32_t count = 0) {
    Slot& s = g_slots[i];
    kos_gfx_event_t ev;
    ev.type = type;
    ev.window = make_handle(i, s.gen);
    ev.key = key;
    ev.text = text;
    ev.modifiers = mods;
    ev.flags = flags;
    ev.count = count;
    ev.time_ms = time;
    const uint32_t N = KOS_GFX_EVENT_QUEUE;
    if (s.dropped && s.q_count + 2u <= N) {
        kos_gfx_event_t ov = ev;
        ov.type = KOS_GFX_EVENT_OVERFLOW;
        ov.key = ov.text = ov.modifiers = ov.flags = 0;
        ov.count = s.dropped;
        s.dropped = 0;
        q_append(s, ov);
    }
    // Pointer moves are merged: only the newest one waiting matters
    if (type == KOS_GFX_EVENT_MOUSE_MOVE && s.q_count &&
        s.q[(s.q_head + s.q_count - 1u) % N].ev.type == KOS_GFX_EVENT_MOUSE_MOVE) {
        s.q[(s.q_head + s.q_count - 1u) % N].ev = ev;
        return;
    }
    if (s.q_count < N) { q_append(s, ev); return; }
    if (type == KOS_GFX_EVENT_MOUSE_MOVE || type == KOS_GFX_EVENT_MOUSE_WHEEL) return;  // dropped, not counted
    if (type == KOS_GFX_EVENT_KEY_DOWN) { ++s.dropped; return; }
    uint32_t k = 0;
    while (k < s.q_count && s.q[(s.q_head + k) % N].ev.type != KOS_GFX_EVENT_KEY_DOWN &&
           s.q[(s.q_head + k) % N].ev.type != KOS_GFX_EVENT_MOUSE_MOVE) ++k;
    if (k == s.q_count) k = 0;                    // nothing but must-keep events: lose the oldest
    for (; k + 1 < s.q_count; ++k) s.q[(s.q_head + k) % N] = s.q[(s.q_head + k + 1) % N];
    --s.q_count;
    ++s.dropped;
    q_append(s, ev);
}

// Take slot i's next event into *out. False when it has none.
bool pop_event(uint32_t i, kos_gfx_event_t* out) {
    Slot& s = g_slots[i];
    if (s.q_count) {
        *out = s.q[s.q_head].ev;
        s.q_head = (s.q_head + 1u) % KOS_GFX_EVENT_QUEUE;
        --s.q_count;
        return true;
    }
    if (s.dropped) {                              // lost events and nothing after them
        out->type = KOS_GFX_EVENT_OVERFLOW;
        out->window = make_handle(i, s.gen);
        out->key = out->text = out->modifiers = out->flags = 0;
        out->count = s.dropped;
        out->time_ms = now_ms();
        s.dropped = 0;
        return true;
    }
    return false;
}

// ------------------------------------------------------------- keyboard

struct Raw { uint8_t code; uint8_t ext; uint8_t release; bool consumed; uint32_t time; };
bool g_menu_keys[256];
Raw g_raw[kRawRing];
uint32_t g_raw_head = 0, g_raw_count = 0;
uint8_t g_raw_e0 = 0, g_raw_skip = 0;
smp::SpinLock g_raw_lock;

// Set-1 scancode -> KOS_GFX_KEY_* or the unshifted ASCII character of the
// key on a US keyboard: the key's position, whatever the layout (`text` follows it).
uint32_t key_code(uint8_t code, bool ext) {
    if (ext) {
        switch (code) {
            case 0x1C: return KOS_GFX_KEY_ENTER;       // keypad Enter
            case 0x1D: return KOS_GFX_KEY_CTRL;        // right Ctrl
            case 0x38: return KOS_GFX_KEY_ALT;         // right Alt / AltGr
            case 0x35: return '/';                     // keypad /
            default: break;                            // navigation keys: same as the keypad's
        }
    }
    static const char kMain[0x3A] = {
        0, 0, '1','2','3','4','5','6','7','8','9','0','-','=', 0, 0,
        'q','w','e','r','t','y','u','i','o','p','[',']', 0, 0, 'a','s',
        'd','f','g','h','j','k','l',';','\'','`', 0, '\\','z','x','c','v',
        'b','n','m',',','.','/', 0, '*', 0, ' '
    };
    switch (code) {
        case 0x01: return KOS_GFX_KEY_ESCAPE;
        case 0x0E: return KOS_GFX_KEY_BACKSPACE;
        case 0x0F: return KOS_GFX_KEY_TAB;
        case 0x1C: return KOS_GFX_KEY_ENTER;
        case 0x1D: return KOS_GFX_KEY_CTRL;
        case 0x2A: case 0x36: return KOS_GFX_KEY_SHIFT;
        case 0x38: return KOS_GFX_KEY_ALT;
        case 0x47: return KOS_GFX_KEY_HOME;
        case 0x48: return KOS_GFX_KEY_UP;
        case 0x49: return KOS_GFX_KEY_PAGEUP;
        case 0x4B: return KOS_GFX_KEY_LEFT;
        case 0x4D: return KOS_GFX_KEY_RIGHT;
        case 0x4F: return KOS_GFX_KEY_END;
        case 0x50: return KOS_GFX_KEY_DOWN;
        case 0x51: return KOS_GFX_KEY_PAGEDOWN;
        case 0x52: return KOS_GFX_KEY_INSERT;
        case 0x53: return KOS_GFX_KEY_DELETE;
        case 0x4A: return '-';                         // keypad -
        case 0x4E: return '+';                         // keypad +
        case 0x57: return KOS_GFX_KEY_F1 + 10;
        case 0x58: return KOS_GFX_KEY_F1 + 11;
        default: break;
    }
    if (code >= 0x3B && code <= 0x44) return KOS_GFX_KEY_F1 + (code - 0x3Bu);
    if (code < sizeof(kMain) && kMain[code]) return (uint32_t)(uint8_t)kMain[code];
    return KOS_GFX_KEY_UNKNOWN;
}

// Window manager state of the keyboard as programs see it
uint32_t g_mods = 0;                  // KOS_GFX_MOD_*
uint8_t  g_mod_down = 0;              // bit per modifier key (left/right kept apart)

// Character a key produces on the keyboard's layout with the modifiers as
// they are (AltGr: the right Alt), 0 if none.
uint32_t key_text(uint32_t key, uint8_t code, bool ext, uint32_t mods) {
    switch (key) {
        case KOS_GFX_KEY_ENTER: return '\n';
        case KOS_GFX_KEY_TAB: return '\t';
        case KOS_GFX_KEY_BACKSPACE: return '\b';
        case KOS_GFX_KEY_ESCAPE: return 0x1B;
        default: break;
    }
    if (key < 0x20 || key > 0x7E) return 0;
    char c = (char)key;                               // keypad keys: the same on every layout
    if (!ext && code != 0x4A && code != 0x4E && code != 0x37 && !kos::drivers::keyboard::layout::KeypadDigit(code))
        c = kos::drivers::keyboard::layout::Translate(code, (mods & KOS_GFX_MOD_SHIFT) != 0, (g_mod_down & 0x20) != 0);
    if (!c) return 0;
    if ((mods & KOS_GFX_MOD_CTRL) && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
        return (uint32_t)((c | 0x20) - 'a' + 1);       // Ctrl+letter: 1..26
    return (uint32_t)(uint8_t)c;
}

// The keypad's 7..9 4..6 1..3 0 . keys: their digit while Num Lock is on
// (with Shift as it is), else the navigation key. What each gave when
// pressed, for its release: Num Lock or Shift may change in between.
uint32_t g_pad_key[0x53 - 0x47 + 1];

uint32_t keypad_key(const Raw& k, uint32_t key) {
    namespace layout = kos::drivers::keyboard::layout;
    const char digit = k.ext ? 0 : layout::KeypadDigit(k.code);
    if (!digit) return key;
    uint32_t& held = g_pad_key[k.code - 0x47];
    if (k.release) {
        const uint32_t was = held;
        held = 0;
        return was ? was : key;
    }
    if (!held) held = layout::KeypadDigits((g_mods & KOS_GFX_MOD_SHIFT) != 0) ? (uint32_t)(uint8_t)digit : key;
    return held;                                       // auto-repeat: the same key
}

int32_t  g_focus_slot = -1;           // slot with the keyboard, -1 none
uint32_t g_focus_gen = 0;

void update_mods(uint8_t code, bool ext, bool release) {
    uint8_t bit = 0;
    if (!ext && code == 0x2A) bit = 0x01;            // left Shift
    else if (!ext && code == 0x36) bit = 0x02;       // right Shift
    else if (code == 0x1D) bit = ext ? 0x08 : 0x04;  // Ctrl
    else if (code == 0x38) bit = ext ? 0x20 : 0x10;  // Alt
    if (!bit) return;
    if (release) g_mod_down = (uint8_t)(g_mod_down & ~bit); else g_mod_down = (uint8_t)(g_mod_down | bit);
    g_mods = ((g_mod_down & 0x03) ? KOS_GFX_MOD_SHIFT : 0) |
             ((g_mod_down & 0x0C) ? KOS_GFX_MOD_CTRL : 0) |
             ((g_mod_down & 0x30) ? KOS_GFX_MOD_ALT : 0);
}

// Slot i lost the keyboard: release what it holds, then tell it. Lock held.
void focus_out(uint32_t i, uint32_t time) {
    Slot& s = g_slots[i];
    for (uint32_t k = 0; k < s.ndown; ++k)
        push_event(i, KOS_GFX_EVENT_KEY_UP, s.down[k], 0, g_mods, 0, time);
    s.ndown = 0;
    push_event(i, KOS_GFX_EVENT_FOCUS_OUT, 0, 0, g_mods, 0, time);
}

// Follow the desktop's focus and hand the queued scancodes to the window
// that has it. Window manager thread only.
void deliver_keyboard(bool desktop_menu_captures_keys) {
    const uint32_t time = now_ms();
    const uint32_t focused = desktop_menu_captures_keys ? 0 : kos::ui::GetFocusedWindow();
    {
        Locked g;
        int32_t now = -1;
        for (uint32_t i = 0; i < kMaxSlots && focused; ++i)
            if (g_slots[i].state == State::Open && g_slots[i].wm_window == focused) { now = (int32_t)i; break; }
        const bool same = now == g_focus_slot && (now < 0 || g_slots[now].gen == g_focus_gen);
        if (!same) {
            if (g_focus_slot >= 0 && g_slots[g_focus_slot].state == State::Open &&
                g_slots[g_focus_slot].gen == g_focus_gen)
                focus_out((uint32_t)g_focus_slot, time);
            if (now >= 0) {
                g_slots[now].ndown = 0;
                push_event((uint32_t)now, KOS_GFX_EVENT_FOCUS_IN, 0, 0, g_mods, 0, time);
            }
            g_focus_slot = now;
            g_focus_gen = now >= 0 ? g_slots[now].gen : 0;
        }
    }

    Raw batch[kRawRing];
    uint32_t n = 0;
    {
        const uint32_t f = smp::SpinLockIrqSave(g_raw_lock);
        while (g_raw_count && n < kRawRing) {
            batch[n++] = g_raw[g_raw_head];
            g_raw_head = (g_raw_head + 1u) % kRawRing;
            --g_raw_count;
        }
        smp::SpinUnlockIrqRestore(g_raw_lock, f);
    }
    if (!n) return;
    Locked g;
    for (uint32_t r = 0; r < n; ++r) {
        const Raw& k = batch[r];
        update_mods(k.code, k.ext != 0, k.release != 0);
        const uint32_t key = keypad_key(k, key_code(k.code, k.ext != 0));
        if (k.consumed || key == KOS_GFX_KEY_UNKNOWN || g_focus_slot < 0) continue;
        const uint32_t i = (uint32_t)g_focus_slot;
        Slot& s = g_slots[i];
        if (s.state != State::Open || s.gen != g_focus_gen) continue;
        uint32_t d = 0;
        while (d < s.ndown && s.down[d] != key) ++d;
        if (k.release) {
            if (d == s.ndown) continue;               // pressed before the window had focus
            s.down[d] = s.down[--s.ndown];
            push_event(i, KOS_GFX_EVENT_KEY_UP, key, 0, g_mods, 0, k.time);
        } else {
            const bool repeat = d < s.ndown;          // the keyboard's own auto-repeat
            if (!repeat && s.ndown < kMaxDownKeys) s.down[s.ndown++] = key;
            push_event(i, KOS_GFX_EVENT_KEY_DOWN, key, key_text(key, k.code, k.ext != 0, g_mods), g_mods,
                       repeat ? KOS_GFX_EVF_REPEAT : 0, k.time);
        }
    }
}

// ------------------------------------------------------------- the window

void AppWindowComponent::Render() {
    kos::gfx::WindowDesc d;
    if (!window || !kos::ui::GetWindowDesc(window, d)) return;
    // Client area as the window manager clips it
    const uint32_t cx = d.x + 1, cy = d.y + TitleBarHeight() + 1;
    const uint32_t cw = d.w > 2 ? d.w - 2 : 0;
    const uint32_t ch = d.h > TitleBarHeight() + 2 ? d.h - TitleBarHeight() - 2 : 0;
    const uint32_t* px;
    uint32_t w, h, surface;
    {
        Locked g;
        Slot& s = g_slots[slot];
        surface = s.surface;
        px = (s.state == State::Open || s.state == State::Closing) ? s.front : nullptr;
        w = s.width;
        h = s.height;
        s.drawing = px;
    }
    // One window pixel per screen pixel: the compositor has no scaling, and
    // the window's client area is exactly the surface size.
    if (px && surface) Compositor::DrawSurface(cx, cy, w, h, surface);
    else if (px) Compositor::DrawImage(cx, cy, w, h, px, w);
    else Compositor::FillRect(cx, cy, cw, ch, 0xFF000000u);
    if (w < cw) Compositor::FillRect(cx + w, cy, cw - w, ch, 0xFF000000u);
    if (h < ch) Compositor::FillRect(cx, cy + h, w < cw ? w : cw, ch - h, 0xFF000000u);
    Locked g;
    g_slots[slot].drawing = nullptr;
}

// Mouse events for windows opened with ABI 2 (window manager thread). The
// desktop hands every mouse event to the window under the pointer; a window
// that got a press keeps the pointer until its buttons are up: the window
// manager asks MouseCapture() before its own hit test.
bool AppWindowComponent::OnInputEvent(const kos::input::InputEvent& ev) {
    using kos::input::EventType;
    if (ev.type == EventType::MouseScroll) {
        kos::gfx::WindowDesc d;
        if (!window || !ev.scroll_data.dy || !kos::ui::GetWindowDesc(window, d)) return false;
        const int32_t x = ev.scroll_data.x - (int32_t)(d.x + 1);
        const int32_t y = ev.scroll_data.y - (int32_t)(d.y + TitleBarHeight() + 1);
        Locked g;
        Slot& s = g_slots[slot];
        if (s.state != State::Open || s.abi < 3) return false;
        if (x < 0 || y < 0 || (uint32_t)x >= s.width || (uint32_t)y >= s.height) return false;
        push_event(slot, KOS_GFX_EVENT_MOUSE_WHEEL, (uint32_t)x, (uint32_t)y, g_mods, (uint32_t)ev.scroll_data.dy,
                   ev.timestamp_ms ? ev.timestamp_ms : now_ms(), s.mbuttons);
        return false;           // nothing of the desktop's own to redraw
    }
    if (ev.type != EventType::MousePress && ev.type != EventType::MouseRelease &&
        ev.type != EventType::MouseMove) return false;
    kos::gfx::WindowDesc d;
    if (!window || !kos::ui::GetWindowDesc(window, d)) return false;
    const int32_t x = ev.mouse_data.x - (int32_t)(d.x + 1);
    const int32_t y = ev.mouse_data.y - (int32_t)(d.y + TitleBarHeight() + 1);
    Locked g;
    Slot& s = g_slots[slot];
    if (s.state != State::Open || s.abi < 2) return false;
    const bool inside = x >= 0 && y >= 0 && (uint32_t)x < s.width && (uint32_t)y < s.height;
    const uint32_t now = ev.mouse_data.buttons & 0x07u;
    const uint32_t t = ev.timestamp_ms ? ev.timestamp_ms : now_ms();
    const uint32_t changed = ev.mouse_data.changed_button & 7u;
    if (ev.type == EventType::MousePress) {
        if (!inside || !changed || (s.mbuttons & changed)) return false;
        if (changed == KOS_GFX_BUTTON_RIGHT && kos::ui::GetFocusedWindow() != window) {
            kos::ui::BringToFront(window);
            kos::ui::SetFocusedWindow(window);
        }
        s.mbuttons |= changed;
        push_event(slot, KOS_GFX_EVENT_MOUSE_DOWN, (uint32_t)x, (uint32_t)y, g_mods, changed, t, s.mbuttons);
    } else {
        // Reconcile an edge lost to a full input queue when the next packet
        // arrives. Never invent a press from buttons held on another window.
        uint32_t released = s.mbuttons & ~now;
        const bool had_capture = s.mbuttons != 0;
        while (released) {
            const uint32_t b = released & (0u - released);
            released &= ~b;
            s.mbuttons &= ~b;
            push_event(slot, KOS_GFX_EVENT_MOUSE_UP, (uint32_t)x, (uint32_t)y, g_mods, b, t, s.mbuttons);
        }
        if (ev.type == EventType::MouseRelease) {
            if (!had_capture) return false;
            s.last_mx = x;
            s.last_my = y;
            return false;
        }
        if (!inside && !s.mbuttons) return false;
        if (x == s.last_mx && y == s.last_my) return false;
        push_event(slot, KOS_GFX_EVENT_MOUSE_MOVE, (uint32_t)x, (uint32_t)y, g_mods, 0, t, s.mbuttons);
    }
    s.last_mx = x;
    s.last_my = y;
    return false;           // nothing of the desktop's own to redraw
}

bool AppWindowComponent::OnCloseRequested() {
    // The program decides: the window stays until it calls kos_gfx_close().
    Locked g;
    if (g_slots[slot].state == State::Open)
        push_event(slot, KOS_GFX_EVENT_CLOSE, 0, 0, g_mods, 0, now_ms());
    return true;
}

// Window manager side: remove the desktop window and free the surface.
// Returns false (try again next tick) while a Present is still copying.
bool teardown(uint32_t i) {
    uint32_t win;
    uint32_t *front, *back;
    {
        Locked g;
        Slot& s = g_slots[i];
        if (s.presenting) return false;
        win = s.wm_window;
        front = s.front;
        back = s.back;
        g_surface_bytes -= s.surface_bytes;
        s.wm_window = 0;
        s.front = s.back = nullptr;
        s.surface = 0;
        s.surface_bytes = 0;
    }
    if (win) {
        (void)WindowRegistry::Instance().UnregisterComponent(win);
        kos::gfx::WindowDesc d;
        if (kos::ui::GetWindowDesc(win, d)) kos::ui::CloseWindow(win);
        kos::ui::RequestRedraw();
    }
    if (front) kos::memory::Heap::Free(front);
    if (back) kos::memory::Heap::Free(back);
    Locked g;
    g_slots[i].comp.window = 0;
    g_slots[i].state = State::Free;
    return true;
}

// Release a slot Open could not finish (called by the opener).
void abandon(uint32_t i) {
    uint32_t *front, *back;
    {
        Locked g;
        Slot& s = g_slots[i];
        front = s.front;
        back = s.back;
        g_surface_bytes -= s.surface_bytes;
        s.front = s.back = nullptr;
        s.surface = 0;
        s.surface_bytes = 0;
        s.state = State::Free;
    }
    if (front) kos::memory::Heap::Free(front);
    if (back) kos::memory::Heap::Free(back);
}

// Every page of [p, p + len) is mapped in the caller's address space.
bool readable(const void* p, uint32_t len) {
    const uint32_t start = (uint32_t)p & ~0xFFFu;
    const uint32_t end = (uint32_t)p + len;          // no wrap: checked by the caller
    for (uint32_t a = start; a < end; a += 0x1000u) {
        if (!kos::memory::Paging::GetPhys((virt_addr_t)a)) return false;
        if (a + 0x1000u < a) break;
    }
    return true;
}

// Checks a surface against a window of w x h. KOS_GFX_OK or an error.
int32_t check_surface(const kos_gfx_surface_t* sf, uint32_t w, uint32_t h, bool user) {
    if (!sf) return KOS_GFX_E_INVALID;
    if (sf->struct_size < kSurfaceV1Size) return KOS_GFX_E_INVALID;
    if (sf->format != KOS_GFX_FORMAT_XRGB8888) return KOS_GFX_E_UNSUPPORTED;
    if (sf->width != w || sf->height != h) return KOS_GFX_E_INVALID;
    const uint32_t row = w * 4u;                     // w <= KOS_GFX_MAX_WIDTH: no overflow
    if (sf->stride < row || (sf->stride & 3u)) return KOS_GFX_E_INVALID;
    const uint32_t addr = (uint32_t)sf->pixels;
    if (!addr || (addr & 3u)) return KOS_GFX_E_INVALID;
    const uint64_t need = (uint64_t)sf->stride * (uint64_t)(h - 1u) + row;
    if ((uint64_t)sf->length < need) return KOS_GFX_E_INVALID;
    if ((uint64_t)addr + need > 0x100000000ull) return KOS_GFX_E_INVALID;
    if (!user && !readable(sf->pixels, (uint32_t)need)) return KOS_GFX_E_INVALID;
    return KOS_GFX_OK;
}

uint32_t create_window(uint32_t i) {
    uint32_t w, h;
    char title[KOS_GFX_TITLE_MAX];
    {
        Locked g;
        w = g_slots[i].width;
        h = g_slots[i].height;
        for (uint32_t k = 0; k < sizeof(title); ++k) title[k] = g_slots[i].title[k];
    }
    kos::gfx::Rect area{};
    bool maximized;
    { Locked g; maximized = g_slots[i].maximized; }
    const bool placed = maximized && kos::ui::GetWorkArea(area);
    const uint32_t win = kos::ui::CreateWindowEx(placed ? area.x : kAutoCoord, placed ? area.y : kAutoCoord,
                                                 w + 2u, h + TitleBarHeight() + 2u,
                                                 0xFF000000u, title, WindowRole::Normal,
                                                 WF_Minimizable | WF_Closable);
    if (!win) return 0;
    Slot& s = g_slots[i];
    s.comp.slot = i;
    s.comp.window = win;
    if (!WindowRegistry::Instance().RegisterComponent(&s.comp, win)) {
        kos::ui::CloseWindow(win);
        return 0;
    }
    (void)kos::ui::SetWindowComponent(win, &s.comp);
    kos::ui::BringToFront(win);
    kos::ui::SetFocusedWindow(win);
    kos::ui::InvalidateWindow(win);
    return win;
}

} // namespace

// ------------------------------------------------------------- API

bool Available() { return graphics_desktop(); }

static int32_t OpenImpl(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out, bool queued) {
    if (!desc || !out) return KOS_GFX_E_INVALID;
    if (desc->struct_size < sizeof(kos_gfx_window_desc_t)) return KOS_GFX_E_INVALID;
    if (desc->abi_version == 0) return KOS_GFX_E_INVALID;
    if (desc->abi_version > KOS_GFX_ABI_VERSION) return KOS_GFX_E_UNSUPPORTED;
    const bool maximized = desc->flags == KOS_GFX_WINDOW_MAXIMIZED;
    if (desc->format != KOS_GFX_FORMAT_XRGB8888 || (desc->flags != 0 && !maximized) ||
        (maximized && desc->abi_version < 4)) return KOS_GFX_E_UNSUPPORTED;
    if (desc->width == 0 || desc->height == 0 ||
        desc->width > KOS_GFX_MAX_WIDTH || desc->height > KOS_GFX_MAX_HEIGHT) return KOS_GFX_E_INVALID;
    if (!graphics_desktop()) return KOS_GFX_E_UNAVAILABLE;

    // A maximized window's client area: the work area less the frame, at
    // most what the program asked for.
    uint32_t width = desc->width, height = desc->height;
    if (maximized) {
        kos::gfx::Rect area{};
        if (!kos::ui::GetWorkArea(area)) return KOS_GFX_E_UNAVAILABLE;
        const uint32_t frame_h = TitleBarHeight() + 2u;
        if (area.w <= 2u || area.h <= frame_h) return KOS_GFX_E_UNAVAILABLE;
        if (area.w - 2u < width) width = area.w - 2u;
        if (area.h - frame_h < height) height = area.h - frame_h;
    }

    const uint32_t pd = current_pd();
    const uint32_t tid = current_tid();

    // Reserve a slot first, so the per-process limit holds with several threads.
    int32_t idx = -1;
    {
        Locked g;
        uint32_t mine = 0;
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            const State st = g_slots[i].state;
            if (st != State::Free && g_slots[i].owner_pd == pd) ++mine;
            if (st == State::Free && idx < 0) idx = (int32_t)i;
        }
        if (mine >= (queued ? KOS_USER_GFX_WINDOWS : KOS_GFX_MAX_WINDOWS) || idx < 0) return KOS_GFX_E_LIMIT;
        const uint32_t two = width * height * 8u;   // <= 8 MiB (1280x800)
        if (g_surface_bytes + two > kSurfaceBudget) return KOS_GFX_E_NO_MEMORY;
        g_surface_bytes += two;
        Slot& s = g_slots[idx];
        s.surface_bytes = two;
        s.state = State::Reserved;      // not visible to the API or Service yet
        s.owner_pd = pd;
        s.owner_tid = tid;
        s.width = width;
        s.height = height;
        s.maximized = maximized;
        uint32_t k = 0;
        for (; k + 1 < KOS_GFX_TITLE_MAX && desc->title[k]; ++k) {
            const char c = desc->title[k];
            s.title[k] = (c >= 32 && c < 127) ? c : '?';
        }
        s.title[k] = 0;
        s.front = s.back = nullptr;
        s.queued = queued;
        s.presenting = false;
        s.drawing = nullptr;
        s.surface = 0;
        s.frames = 0;
        s.frame_at_us = 0;
        s.wm_window = 0;
        s.q_head = s.q_count = 0;
        s.dropped = 0;
        s.ndown = 0;
        s.abi = desc->abi_version;
        s.mbuttons = 0;
        s.last_mx = s.last_my = -100000;
        s.comp.window = 0;
        next_gen(s);
    }

    // The two frames the window shows: it starts black.
    const uint32_t bytes = width * height * 4u;   // <= 1280*800*4, no overflow
    uint32_t* front = (uint32_t*)kos::memory::Heap::Alloc(bytes, 16);
    uint32_t* back = front ? (uint32_t*)kos::memory::Heap::Alloc(bytes, 16) : nullptr;
    { Locked g; g_slots[idx].front = front; g_slots[idx].back = back; }
    if (!front || !back) {
        abandon((uint32_t)idx);
        return KOS_GFX_E_NO_MEMORY;
    }
    for (uint32_t i = 0; i < bytes / 4u; ++i) front[i] = 0xFF000000u;

    kos_gfx_window_t handle;
    {
        Locked g;
        Slot& s = g_slots[idx];
        s.state = State::Pending;
        handle = make_handle((uint32_t)idx, s.gen);
        // The program's first event: the size it must draw
        if (maximized) push_event((uint32_t)idx, KOS_GFX_EVENT_RESIZE, width, height, 0, 0, now_ms());
    }
    kos::ui::RequestRedraw();

    // Wait for the window manager to create the window (never on its own thread).
    if (!queued && tid != g_wm_tid) {
        for (uint32_t waited = 0;; waited += 5) {
            State st;
            { Locked g; st = g_slots[idx].state; }
            if (st == State::Open) break;
            if (st == State::Failed) {
                abandon((uint32_t)idx);
                return KOS_GFX_E_LIMIT;
            }
            if (waited >= kOpenWaitMs) {
                // No desktop to take it (login screen, window manager stuck)
                { Locked g; if (g_slots[idx].state == State::Pending) { next_gen(g_slots[idx]); g_slots[idx].state = State::Closing; } }
                return KOS_GFX_E_UNAVAILABLE;
            }
            kos::process::SchedulerAPI::SleepThread(5);
        }
    }
    *out = handle;
    return KOS_GFX_OK;
}

int32_t Open(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out) {
    return OpenImpl(desc, out, false);
}
int32_t OpenQueued(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out) {
    return OpenImpl(desc, out, true);
}

// One more frame (g_lock held). The active window's are the desktop's measure
// of how smoothly the program in use runs (CPU telemetry, #81).
static void count_frame(Slot& s) {
    ++s.frames;
    if (s.wm_window == 0 || kos::ui::GetFocusedWindow() != s.wm_window) {
        s.frame_at_us = 0;
        return;
    }
    const uint64_t now = kos::process::telemetry::NowUs();
    if (s.frame_at_us && now > s.frame_at_us) {
        const uint64_t us = now - s.frame_at_us;
        // After a pause the program was idle, not slow
        if (us < kos::process::telemetry::kFramePauseUs) kos::process::telemetry::RecordFrame((uint32_t)us);
    }
    s.frame_at_us = now;
}

static int32_t PresentImpl(kos_gfx_window_t window, const kos_gfx_surface_t* surface, bool user) {
    if (!graphics_desktop()) return KOS_GFX_E_UNAVAILABLE;
    const uint32_t pd = current_pd();
    uint32_t w, h;
    int32_t i;
    {
        Locked g;
        i = lookup(window, pd);
        if (i < 0) return KOS_GFX_E_HANDLE;
        w = g_slots[i].width;
        h = g_slots[i].height;
    }
    // Everything about the program's buffer is checked before a pixel is read.
    const int32_t bad = check_surface(surface, w, h, user);
    if (bad != KOS_GFX_OK) return bad;
    const uint8_t* src = (const uint8_t*)surface->pixels;
    const uint32_t stride = surface->stride;

    // Claim the back buffer: one Present at a time per window, and not while
    // the window manager is still drawing it (it was the front a moment ago).
    uint32_t* dst = nullptr;
    for (;;) {
        {
            Locked g;
            if (lookup(window, pd) != i) return KOS_GFX_E_HANDLE;   // closed meanwhile
            Slot& s = g_slots[i];
            if ((!user || s.state == State::Open) && !s.presenting && s.drawing != s.back) {
                s.presenting = true;
                dst = s.back;
                break;
            }
        }
        if (user) return KOS_SC_E_AGAIN;
        kos::process::SchedulerAPI::SleepThread(1);
    }

    // Copy outside the lock; the top byte is ignored (XRGB) and set opaque.
    bool copied = true;
    for (uint32_t y = 0; y < h; ++y) {
        uint32_t* out = dst + y * w;
        if (user) {
            namespace u = kos::memory::uaccess;
            const uint32_t row = reinterpret_cast<uint32_t>(src) + y * stride;
            // A copy is at most kMaxCopy bytes: rows wider than 1024 pixels
            // (KOS_GFX_MAX_WIDTH is 1280) come in pieces.
            for (uint32_t done = 0; copied && done < w * 4u; ) {
                const uint32_t n = w * 4u - done < u::kMaxCopy ? w * 4u - done : u::kMaxCopy;
                copied = u::CopyFromUser(reinterpret_cast<uint8_t*>(out) + done, n, row + done, n) == u::Result::Ok;
                done += n;
            }
            if (!copied) break;
            for (uint32_t x = 0; x < w; ++x) out[x] |= 0xFF000000u;
        } else {
            const uint32_t* in = (const uint32_t*)(src + y * stride);
            for (uint32_t x = 0; x < w; ++x) out[x] = in[x] | 0xFF000000u;
        }
    }

    bool published = false;
    {
        Locked g;
        Slot& s = g_slots[i];
        s.presenting = false;
        if (copied && s.back == dst && (s.state == State::Pending || s.state == State::Open)) {
            s.back = s.front;
            s.front = dst;
            s.surface = 0;
            count_frame(s);
            published = true;
        }
    }
    if (published) kos::ui::RequestRedraw();
    if (user && !copied) return KOS_SC_E_ADDRESS;
    return user && !published ? KOS_GFX_E_HANDLE : KOS_GFX_OK;
}

int32_t Present(kos_gfx_window_t window, const kos_gfx_surface_t* surface) {
    return PresentImpl(window, surface, false);
}

int32_t PresentUser(kos_gfx_window_t window, const kos_gfx_surface_t* surface) {
    return PresentImpl(window, surface, true);
}

int32_t CheckWindow(kos_gfx_window_t window, uint32_t width, uint32_t height) {
    if (!graphics_desktop()) return KOS_GFX_E_UNAVAILABLE;
    const uint32_t pd = current_pd();
    Locked g;
    const int32_t i = lookup(window, pd);
    if (i < 0) return KOS_GFX_E_HANDLE;
    return g_slots[i].width == width && g_slots[i].height == height ? KOS_GFX_OK : KOS_GFX_E_INVALID;
}

bool WindowPending(kos_gfx_window_t window) {
    const uint32_t pd = current_pd();
    Locked g;
    const int32_t i = lookup(window, pd);
    return i >= 0 && g_slots[i].state == State::Pending;
}

int32_t PresentSurface(kos_gfx_window_t window, uint32_t surface, uint32_t width, uint32_t height) {
    const int32_t bad = CheckWindow(window, width, height);
    if (bad != KOS_GFX_OK) return bad;
    const uint32_t pd = current_pd();
    bool same;
    {
        Locked g;
        const int32_t i = lookup(window, pd);
        if (i < 0) return KOS_GFX_E_HANDLE;
        Slot& s = g_slots[i];
        same = s.surface == surface;
        s.surface = surface;
        count_frame(s);
    }
    // The desktop leaves a hole for it once; then only the device has work
    if (same) Compositor::SurfaceChanged();
    else kos::ui::RequestRedraw();
    return KOS_GFX_OK;
}

int32_t NextEvent(kos_gfx_window_t window, kos_gfx_event_t* out, uint32_t timeout_ms) {
    if (!graphics_desktop()) return KOS_GFX_E_UNAVAILABLE;
    const uint32_t pd = current_pd();
    {
        Locked g;
        if (window != KOS_GFX_NO_WINDOW && lookup(window, pd) < 0) return KOS_GFX_E_HANDLE;
    }
    if (!out) return KOS_GFX_E_INVALID;
    const uint32_t start = now_ms();
    for (;;) {
        {
            Locked g;
            if (window != KOS_GFX_NO_WINDOW) {
                const int32_t i = lookup(window, pd);
                if (i < 0) return KOS_GFX_E_HANDLE;             // closed while waiting
                if (pop_event((uint32_t)i, out)) return 1;
            } else {
                // The oldest event among this process's windows
                int32_t best = -1;
                for (uint32_t i = 0; i < kMaxSlots; ++i) {
                    const Slot& s = g_slots[i];
                    if ((s.state != State::Pending && s.state != State::Open) || s.owner_pd != pd) continue;
                    if (!s.q_count && !s.dropped) continue;
                    if (best < 0 || !s.q_count ||
                        (g_slots[best].q_count && s.q[s.q_head].seq < g_slots[best].q[g_slots[best].q_head].seq))
                        best = (int32_t)i;
                    if (!s.q_count) break;                       // report lost events first
                }
                if (best >= 0 && pop_event((uint32_t)best, out)) return 1;
            }
        }
        // Waiting sleeps this thread only; the window manager never waits for it.
        if (timeout_ms == 0 || now_ms() - start >= timeout_ms) return 0;
        kos::process::SchedulerAPI::SleepThread(2);
    }
}

int32_t Close(kos_gfx_window_t window) {
    {
        Locked g;
        const int32_t i = lookup(window, current_pd());
        if (i < 0) return KOS_GFX_E_HANDLE;
        next_gen(g_slots[i]);           // the handle is dead from here on
        g_slots[i].state = State::Closing;
    }
    kos::ui::RequestRedraw();
    return KOS_GFX_OK;
}

void ProcessExit(uint32_t pd) {
    bool any = false;
    {
        Locked g;
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            Slot& s = g_slots[i];
            if ((s.state == State::Pending || s.state == State::Open) && s.owner_pd == pd) {
                next_gen(s);
                s.state = State::Closing;
                any = true;
            }
        }
    }
    if (any) {
        kos::console::Logger::Log("gfx: closed windows left open by an exiting program");
        kos::ui::RequestRedraw();
    }
}

uint32_t MouseCapture() {
    Locked g;
    for (uint32_t i = 0; i < kMaxSlots; ++i)
        if (g_slots[i].state == State::Open && g_slots[i].mbuttons && g_slots[i].wm_window)
            return g_slots[i].wm_window;
    return 0;
}

void Service(bool desktop_menu_captures_keys) {
    g_wm_tid = current_tid();
    auto* sch = kos::process::g_scheduler;
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        State st;
        uint32_t owner_tid, win;
        bool queued;
        {
            Locked g;
            st = g_slots[i].state;
            owner_tid = g_slots[i].owner_tid;
            win = g_slots[i].wm_window;
            queued = g_slots[i].queued;
        }
        switch (st) {
            case State::Pending: {
                const uint32_t w = create_window(i);
                Locked g;
                Slot& s = g_slots[i];
                if (s.state != State::Pending) {   // closed meanwhile: tear down next tick
                    s.wm_window = w;
                    break;
                }
                if (w) { s.wm_window = w; s.state = State::Open; }
                else s.state = State::Failed;
                break;
            }
            case State::Open: {
                // The thread that opened it was ended without the program exiting
                if (owner_tid && sch && !sch->IsAlive(owner_tid)) {
                    { Locked g; if (g_slots[i].state == State::Open) { next_gen(g_slots[i]); g_slots[i].state = State::Closing; } }
                    teardown(i);
                    break;
                }
                // Its desktop window went away without asking (nothing else closes it today)
                kos::gfx::WindowDesc d;
                if (win && !kos::ui::GetWindowDesc(win, d)) {
                    (void)WindowRegistry::Instance().UnregisterComponent(win);
                    Locked g;
                    g_slots[i].wm_window = 0;
                    g_slots[i].comp.window = 0;
                    push_event(i, KOS_GFX_EVENT_CLOSE, 0, 0, g_mods, 0, now_ms());
                }
                break;
            }
            case State::Closing:
                teardown(i);
                break;
            case State::Failed:
                // Normally freed by the opener; not if nobody waits for it
                if (queued || owner_tid == g_wm_tid || (owner_tid && sch && !sch->IsAlive(owner_tid))) teardown(i);
                break;
            default:
                break;
        }
    }
    deliver_keyboard(desktop_menu_captures_keys);
}

void OnScancode(uint8_t b) {
    const uint32_t f = smp::SpinLockIrqSave(g_raw_lock);
    if (g_raw_skip) --g_raw_skip;                            // rest of a Pause sequence
    else if (b == 0xE1) g_raw_skip = 5;                      // Pause: E1 1D 45 E1 9D C5
    else if (b == 0xE0) g_raw_e0 = 1;
    else if (b == 0xF0) g_raw_skip = 1;                      // stray set-2 break: skip its code
    else {
        const uint8_t code = b & 0x7Fu;
        const uint8_t ext = g_raw_e0;
        g_raw_e0 = 0;
        // Assign the whole key gesture to the menu at the input boundary.
        // The menu may dismiss before the app queue is drained or key-up arrives.
        const bool released = (b & 0x80u) != 0;
        bool& held_by_menu = g_menu_keys[code + (ext ? 128u : 0u)];
        if (!released && kos::ui::DesktopMenuActive()) held_by_menu = true;
        const bool consumed = held_by_menu;
        if (released) held_by_menu = false;
        // E0 2A / E0 37: the fake Shift and the PrintScreen key
        if (!(ext && (code == 0x2A || code == 0x36 || code == 0x37)) && g_raw_count < kRawRing) {
            Raw& r = g_raw[(g_raw_head + g_raw_count) % kRawRing];
            r.code = code;
            r.ext = ext;
            r.release = released;
            r.consumed = consumed;
            r.time = now_ms();
            ++g_raw_count;
        }
    }
    smp::SpinUnlockIrqRestore(g_raw_lock, f);
    if (g_raw_count) kos::ui::RequestRedraw();               // wake the window manager
}

bool IsAppWindow(uint32_t windowId) {
    if (!windowId) return false;
    Locked g;
    for (uint32_t i = 0; i < kMaxSlots; ++i)
        if (g_slots[i].state == State::Open && g_slots[i].wm_window == windowId) return true;
    return false;
}

uint32_t OpenCount() {
    Locked g;
    uint32_t n = 0;
    for (uint32_t i = 0; i < kMaxSlots; ++i)
        if (g_slots[i].state == State::Open || g_slots[i].state == State::Pending) ++n;
    return n;
}

}}}
