// Backend of the application graphics API (see include/ui/app_gfx.hpp).
//
// A fixed table of slots holds the windows programs open. Program threads
// (any CPU) and the window manager's thread share it under one spinlock;
// nothing slow happens while it is held. Each slot belongs to the address
// space (process) that opened it, and handles carry a generation number so a
// closed handle never names the next window put in the same slot.

#include <ui/app_gfx.hpp>
#include <ui/component.hpp>
#include <ui/framework.hpp>
#include <ui/window_registry.hpp>
#include <graphics/compositor.hpp>
#include <graphics/framebuffer.hpp>
#include <memory/heap.hpp>
#include <memory/paging.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <kernel/globals.hpp>
#include <console/logger.hpp>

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
    bool OnInputEvent(const kos::input::InputEvent&) override { return false; }
    bool OnCloseRequested() override;
    const char* GetName() const override { return "AppWindow"; }
};

struct Slot {
    State    state;
    uint32_t gen;          // bumped whenever the slot is taken or closed
    uint32_t owner_pd;     // address space of the process that opened it
    uint32_t owner_tid;    // thread that opened it
    uint32_t width, height;
    char     title[KOS_GFX_TITLE_MAX];
    // The desktop's copies of the window content, width x height, packed.
    // `front` is the last complete frame (what Render draws); Present copies
    // the next one into `back` and then swaps them, so a frame is never
    // shown half-copied and never changes once delivered.
    uint32_t* front;
    uint32_t* back;
    uint32_t  surface_bytes;   // both buffers, counted in g_surface_bytes
    bool      presenting;      // a Present is copying into `back`
    const uint32_t* drawing;   // buffer Render is reading, or null
    uint32_t  frames;          // frames presented
    uint32_t wm_window;    // framework window id, 0 until created
    bool     close_requested;  // the user clicked the close button
    AppWindowComponent comp;
};

Slot g_slots[kMaxSlots];
smp::SpinLock g_lock;
uint32_t g_surface_bytes = 0;     // surface memory held by all windows
volatile uint32_t g_wm_tid = 0;   // the window manager's thread, once known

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
    if ((s.gen & 0xFFFFFFu) != (h >> 8) || s.owner_pd != pd) return -1;
    return (int32_t)(idx - 1);
}

void next_gen(Slot& s) {
    s.gen = (s.gen + 1u) & 0xFFFFFFu;
    if (s.gen == 0) s.gen = 1;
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
    uint32_t w, h;
    {
        Locked g;
        Slot& s = g_slots[slot];
        px = (s.state == State::Open || s.state == State::Closing) ? s.front : nullptr;
        w = s.width;
        h = s.height;
        s.drawing = px;
    }
    // One window pixel per screen pixel: the compositor has no scaling, and
    // the window's client area is exactly the surface size.
    if (px) Compositor::DrawImage(cx, cy, w, h, px, w);
    else Compositor::FillRect(cx, cy, cw, ch, 0xFF000000u);
    if (w < cw) Compositor::FillRect(cx + w, cy, cw - w, ch, 0xFF000000u);
    if (h < ch) Compositor::FillRect(cx, cy + h, w < cw ? w : cw, ch - h, 0xFF000000u);
    Locked g;
    g_slots[slot].drawing = nullptr;
}

bool AppWindowComponent::OnCloseRequested() {
    // The program decides: the window stays until it calls kos_gfx_close().
    Locked g;
    Slot& s = g_slots[slot];
    if (s.state == State::Open) s.close_requested = true;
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
int32_t check_surface(const kos_gfx_surface_t* sf, uint32_t w, uint32_t h) {
    if (!sf) return KOS_GFX_E_INVALID;
    if (sf->struct_size < kSurfaceV1Size) return KOS_GFX_E_INVALID;
    if (sf->format != KOS_GFX_FORMAT_XRGB8888) return KOS_GFX_E_UNSUPPORTED;
    if (sf->width != w || sf->height != h) return KOS_GFX_E_INVALID;
    const uint32_t row = w * 4u;                     // w <= 1024: no overflow
    if (sf->stride < row || (sf->stride & 3u)) return KOS_GFX_E_INVALID;
    const uint32_t addr = (uint32_t)sf->pixels;
    if (!addr || (addr & 3u)) return KOS_GFX_E_INVALID;
    const uint64_t need = (uint64_t)sf->stride * (uint64_t)(h - 1u) + row;
    if ((uint64_t)sf->length < need) return KOS_GFX_E_INVALID;
    if ((uint64_t)addr + need > 0x100000000ull) return KOS_GFX_E_INVALID;
    if (!readable(sf->pixels, (uint32_t)need)) return KOS_GFX_E_INVALID;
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
    const uint32_t win = kos::ui::CreateWindowEx(kAutoCoord, kAutoCoord, w + 2u, h + TitleBarHeight() + 2u,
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

int32_t Open(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out) {
    if (!desc || !out) return KOS_GFX_E_INVALID;
    if (desc->struct_size < sizeof(kos_gfx_window_desc_t)) return KOS_GFX_E_INVALID;
    if (desc->abi_version == 0) return KOS_GFX_E_INVALID;
    if (desc->abi_version > KOS_GFX_ABI_VERSION) return KOS_GFX_E_UNSUPPORTED;
    if (desc->format != KOS_GFX_FORMAT_XRGB8888 || desc->flags != 0) return KOS_GFX_E_UNSUPPORTED;
    if (desc->width == 0 || desc->height == 0 ||
        desc->width > KOS_GFX_MAX_WIDTH || desc->height > KOS_GFX_MAX_HEIGHT) return KOS_GFX_E_INVALID;
    if (!graphics_desktop()) return KOS_GFX_E_UNAVAILABLE;

    const uint32_t pd = current_pd();
    const uint32_t tid = current_tid();

    // Reserve a slot first, so the per-process limit holds with several threads.
    int32_t idx = -1;
    {
        Locked g;
        uint32_t mine = 0;
        for (uint32_t i = 0; i < kMaxSlots; ++i) {
            const State st = g_slots[i].state;
            if ((st == State::Pending || st == State::Open) && g_slots[i].owner_pd == pd) ++mine;
            if (st == State::Free && idx < 0) idx = (int32_t)i;
        }
        if (mine >= KOS_GFX_MAX_WINDOWS || idx < 0) return KOS_GFX_E_LIMIT;
        const uint32_t two = desc->width * desc->height * 8u;   // <= 6 MiB
        if (g_surface_bytes + two > kSurfaceBudget) return KOS_GFX_E_NO_MEMORY;
        g_surface_bytes += two;
        Slot& s = g_slots[idx];
        s.surface_bytes = two;
        s.state = State::Reserved;      // not visible to the API or Service yet
        s.owner_pd = pd;
        s.owner_tid = tid;
        s.width = desc->width;
        s.height = desc->height;
        uint32_t k = 0;
        for (; k + 1 < KOS_GFX_TITLE_MAX && desc->title[k]; ++k) {
            const char c = desc->title[k];
            s.title[k] = (c >= 32 && c < 127) ? c : '?';
        }
        s.title[k] = 0;
        s.front = s.back = nullptr;
        s.presenting = false;
        s.drawing = nullptr;
        s.frames = 0;
        s.wm_window = 0;
        s.close_requested = false;
        s.comp.window = 0;
        next_gen(s);
    }

    // The two frames the window shows: it starts black.
    const uint32_t bytes = desc->width * desc->height * 4u;   // <= 1024*768*4, no overflow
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
    }
    kos::ui::RequestRedraw();

    // Wait for the window manager to create the window (never on its own thread).
    if (tid != g_wm_tid) {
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

int32_t Present(kos_gfx_window_t window, const kos_gfx_surface_t* surface) {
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
    const int32_t bad = check_surface(surface, w, h);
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
            if (!s.presenting && s.drawing != s.back) {
                s.presenting = true;
                dst = s.back;
                break;
            }
        }
        kos::process::SchedulerAPI::SleepThread(1);
    }

    // Copy outside the lock; the top byte is ignored (XRGB) and set opaque.
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t* in = (const uint32_t*)(src + y * stride);
        uint32_t* out = dst + y * w;
        for (uint32_t x = 0; x < w; ++x) out[x] = in[x] | 0xFF000000u;
    }

    {
        Locked g;
        Slot& s = g_slots[i];
        s.presenting = false;
        if (s.back == dst && (s.state == State::Pending || s.state == State::Open)) {
            s.back = s.front;
            s.front = dst;
            ++s.frames;
        }
    }
    kos::ui::RequestRedraw();
    return KOS_GFX_OK;
}

int32_t NextEvent(kos_gfx_window_t window, kos_gfx_event_t* out, uint32_t timeout_ms) {
    (void)timeout_ms;
    if (!graphics_desktop()) return KOS_GFX_E_UNAVAILABLE;
    if (window != KOS_GFX_NO_WINDOW) {
        Locked g;
        if (lookup(window, current_pd()) < 0) return KOS_GFX_E_HANDLE;
    }
    if (!out) return KOS_GFX_E_INVALID;
    return 0;                       // events arrive with issue #8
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

void Service() {
    g_wm_tid = current_tid();
    auto* sch = kos::process::g_scheduler;
    for (uint32_t i = 0; i < kMaxSlots; ++i) {
        State st;
        uint32_t owner_tid, win;
        {
            Locked g;
            st = g_slots[i].state;
            owner_tid = g_slots[i].owner_tid;
            win = g_slots[i].wm_window;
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
                    g_slots[i].close_requested = true;
                }
                break;
            }
            case State::Closing:
                teardown(i);
                break;
            case State::Failed:
                // Normally freed by the opener; not if nobody waits for it
                if (owner_tid == g_wm_tid || (owner_tid && sch && !sch->IsAlive(owner_tid))) teardown(i);
                break;
            default:
                break;
        }
    }
}

uint32_t OpenCount() {
    Locked g;
    uint32_t n = 0;
    for (uint32_t i = 0; i < kMaxSlots; ++i)
        if (g_slots[i].state == State::Open || g_slots[i].state == State::Pending) ++n;
    return n;
}

}}}
