#include <ui/framework.hpp>
#include <ui/input.hpp>
#include <ui/component.hpp>
#include <ui/window_registry.hpp>
#include <lib/string.hpp>
#include <ui/theme.hpp>

using namespace kos::ui;
using namespace kos::gfx;

namespace kos { namespace ui {

static UIWindow g_windows[16];
static uint32_t g_count = 0;
static uint32_t g_nextId = 1;
static uint32_t g_zorder[16]; // store indices into g_windows in z order (back..front)
static uint32_t g_focused_window = 0; // window id with keyboard focus
// Interaction state (mouse-driven window ops) moved from WindowManager
static bool g_dragging = false;
static uint32_t g_dragWin = 0;
static int g_dragOffX = 0, g_dragOffY = 0;
static bool g_resizing = false;
static uint32_t g_resizeWin = 0;
static HitRegion g_resizeRegion = HitRegion::None;

// UI event queue (ring buffer)
static UIEvent g_events[64];
static uint32_t g_evt_head = 0; // next pop
static uint32_t g_evt_tail = 0; // next push
static uint32_t g_evt_count = 0;
static Rect g_work_area = {0, 0, 0, 0};
static bool g_has_work_area = false;
static uint32_t g_auto_place_counter = 0;
static bool g_user_focus_interaction = false;

static int findIndexById(uint32_t id);

static void DrawFrameRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t hi, uint32_t lo) {
    if (w == 0u || h == 0u) return;
    Compositor::FillRect(x, y, w, 1u, hi);
    Compositor::FillRect(x, y + h - 1u, w, 1u, lo);
    Compositor::FillRect(x, y, 1u, h, hi);
    Compositor::FillRect(x + w - 1u, y, 1u, h, lo);
}

static void RenderFramelessWindow(const WindowDesc& d) {
    Compositor::FillRect(d.x, d.y, d.w, d.h, d.bg);
    DrawFrameRect(d.x, d.y, d.w, d.h, theme::kBorderStrong, theme::kBorder);
}

// Window titles are copied here so callers may pass temporary buffers.
// Slots are keyed by window id and stay put when g_windows is compacted.
static constexpr uint32_t kMaxTitleLen = 48;
static char g_title_pool[16][kMaxTitleLen];
static uint32_t g_title_owner[16];

static const char* storeTitle(uint32_t windowId, const char* title) {
    if (!title) return nullptr;
    for (uint32_t s = 0; s < 16; ++s) {
        if (g_title_owner[s] != 0) continue;
        g_title_owner[s] = windowId;
        uint32_t i = 0;
        for (; title[i] && i < kMaxTitleLen - 1; ++i) g_title_pool[s][i] = title[i];
        g_title_pool[s][i] = 0;
        return g_title_pool[s];
    }
    return title; // pool exhausted: fall back to caller's pointer
}

static void releaseTitle(uint32_t windowId) {
    for (uint32_t s = 0; s < 16; ++s) {
        if (g_title_owner[s] == windowId) g_title_owner[s] = 0;
    }
}

static uint8_t zRoleRank(WindowRole role) {
    // Higher rank = more on-top preference. Windows of every kind share one
    // layer, so the one the user picks is really in front.
    switch (role) {
        case WindowRole::Dock: return 2;
        case WindowRole::Desktop: return 0;
        default: return 1;
    }
}

static int zPositionOf(uint32_t idx) {
    for (uint32_t i = 0; i < g_count; ++i) {
        if (g_zorder[i] == idx) return (int)i;
    }
    return -1;
}

// Above every window of its rank or a lower one, below the higher ranks.
static void moveWindowToLayerTop(uint32_t idx) {
    const int cur = zPositionOf(idx);
    if (cur < 0) return;
    const uint8_t rank = zRoleRank(g_windows[idx].role);
    for (uint32_t i = (uint32_t)cur; i + 1 < g_count; ++i) g_zorder[i] = g_zorder[i + 1];
    uint32_t target = g_count - 1;
    while (target > 0 && zRoleRank(g_windows[g_zorder[target - 1]].role) > rank) --target;
    for (uint32_t i = g_count - 1; i > target; --i) g_zorder[i] = g_zorder[i - 1];
    g_zorder[target] = idx;
}

static bool isDescendantOf(const UIWindow& w, uint32_t ancestorId) {
    uint32_t parent = w.parentId;
    for (uint32_t depth = 0; parent != 0 && depth < 16; ++depth) {
        if (parent == ancestorId) return true;
        const int idx = findIndexById(parent);
        parent = idx < 0 ? 0 : g_windows[idx].parentId;
    }
    return false;
}

static Rect effectiveWorkArea() {
    if (g_has_work_area && g_work_area.w > 0 && g_work_area.h > 0) return g_work_area;
    const auto& fb = kos::gfx::GetInfo();
    Rect r;
    r.x = 0; r.y = 0; r.w = fb.width; r.h = fb.height;
    return r;
}

static uint32_t g_placement_inset = 0;
void SetPlacementInset(uint32_t left) { g_placement_inset = left; }

Rect GetPlacementArea(uint32_t height) {
    Rect a = effectiveWorkArea();
    uint32_t top = a.y;
    for (uint32_t i = 0; i < g_count; ++i) {
        if (g_windows[i].role != WindowRole::Desktop) continue;
        const uint32_t bottom = g_windows[i].desc.y + g_windows[i].desc.h + 8u;
        if (bottom > top) top = bottom;
    }
    if (top + height <= a.y + a.h) {
        a.h -= top - a.y;
        a.y = top;
    }
    if (g_placement_inset < a.w / 2u) {
        a.x += g_placement_inset;
        a.w -= g_placement_inset;
    }
    return a;
}

static void clampWindowToArea(WindowDesc& d, uint32_t flags = 0) {
    Rect a = effectiveWorkArea();
    if (a.w == 0 || a.h == 0) return;

    // Frameless widgets (clock, HUD) may be smaller than a regular window.
    const bool frameless = (flags & WF_Frameless) != 0;
    const uint32_t minW = frameless ? 16 : 100;
    const uint32_t minH = frameless ? 16 : 60;

    if (d.w < minW) d.w = minW;
    if (d.h < minH) d.h = minH;
    if (d.w > a.w) d.w = a.w;
    if (d.h > a.h) d.h = a.h;

    if (d.x < a.x) d.x = a.x;
    if (d.y < a.y) d.y = a.y;

    if (d.x + d.w > a.x + a.w) d.x = (a.x + a.w) - d.w;
    if (d.y + d.h > a.y + a.h) d.y = (a.y + a.h) - d.h;
}

static uint32_t rectOverlapArea(const WindowDesc& a, const WindowDesc& b) {
    uint32_t ax2 = a.x + a.w;
    uint32_t ay2 = a.y + a.h;
    uint32_t bx2 = b.x + b.w;
    uint32_t by2 = b.y + b.h;

    uint32_t ix1 = (a.x > b.x) ? a.x : b.x;
    uint32_t iy1 = (a.y > b.y) ? a.y : b.y;
    uint32_t ix2 = (ax2 < bx2) ? ax2 : bx2;
    uint32_t iy2 = (ay2 < by2) ? ay2 : by2;

    if (ix2 <= ix1 || iy2 <= iy1) return 0;
    return (ix2 - ix1) * (iy2 - iy1);
}

static uint64_t totalOverlapAreaForCandidate(const WindowDesc& cand) {
    uint64_t total = 0;
    for (uint32_t i = 0; i < g_count; ++i) {
        if (g_windows[i].state == WindowState::Minimized) continue;
        total += (uint64_t)rectOverlapArea(cand, g_windows[i].desc);
    }
    return total;
}

static uint32_t absDiffU32(uint32_t a, uint32_t b) { return (a > b) ? (a - b) : (b - a); }

static void placeWindowMinOverlap(WindowDesc& d, uint32_t prefX, uint32_t prefY) {
    Rect a = GetPlacementArea(d.h);
    if (a.w == 0 || a.h == 0) return;
    if (d.w > a.w || d.h > a.h) return;

    uint32_t maxX = a.x + a.w - d.w;
    uint32_t maxY = a.y + a.h - d.h;

    // Keep preferred point inside bounds.
    if (prefX < a.x) prefX = a.x;
    if (prefY < a.y) prefY = a.y;
    if (prefX > maxX) prefX = maxX;
    if (prefY > maxY) prefY = maxY;

    uint32_t bestX = prefX;
    uint32_t bestY = prefY;
    uint64_t bestOverlap = ~0ull;
    uint32_t bestDist = 0xFFFFFFFFu;

    const uint32_t step = 24;
    for (uint32_t y = a.y; y <= maxY; y = (y + step <= maxY ? y + step : maxY + 1)) {
        for (uint32_t x = a.x; x <= maxX; x = (x + step <= maxX ? x + step : maxX + 1)) {
            WindowDesc c = d;
            c.x = x;
            c.y = y;
            uint64_t overlap = totalOverlapAreaForCandidate(c);
            uint32_t dist = absDiffU32(x, prefX) + absDiffU32(y, prefY);

            if (overlap < bestOverlap || (overlap == bestOverlap && dist < bestDist)) {
                bestOverlap = overlap;
                bestDist = dist;
                bestX = x;
                bestY = y;
                if (bestOverlap == 0 && bestDist == 0) {
                    d.x = bestX;
                    d.y = bestY;
                    return;
                }
            }
        }
    }

    // Also evaluate preferred exact coordinate (in case it is off-grid and better).
    {
        WindowDesc c = d;
        c.x = prefX;
        c.y = prefY;
        uint64_t overlap = totalOverlapAreaForCandidate(c);
        uint32_t dist = 0;
        if (overlap < bestOverlap || (overlap == bestOverlap && dist < bestDist)) {
            bestX = prefX;
            bestY = prefY;
        }
    }

    d.x = bestX;
    d.y = bestY;
}

static void autoPlaceWindow(WindowDesc& d, WindowRole role, uint32_t parentId) {
    Rect a = GetPlacementArea(d.h);
    if (a.w == 0 || a.h == 0) return;

    if (role == WindowRole::Dialog) {
        int pidx = (parentId != 0) ? findIndexById(parentId) : -1;
        if (pidx >= 0) {
            const WindowDesc& p = g_windows[pidx].desc;
            // Transient dialog: center over parent window.
            d.x = p.x + ((p.w > d.w) ? ((p.w - d.w) / 2) : 0);
            d.y = p.y + ((p.h > d.h) ? ((p.h - d.h) / 2) : 0);
        } else {
            // Dialog without parent: center in work area.
            d.x = a.x + ((a.w > d.w) ? ((a.w - d.w) / 2) : 0);
            d.y = a.y + ((a.h > d.h) ? ((a.h - d.h) / 2) : 0);
        }
    } else if (role == WindowRole::Utility) {
        // Utility windows tend to live near edges; top-right by default.
        uint32_t pad = 8;
        uint32_t rx = (a.w > d.w + pad) ? (a.x + a.w - d.w - pad) : a.x;
        uint32_t ry = (a.h > d.h + pad) ? (a.y + pad) : a.y;
        d.x = rx;
        d.y = ry;
    } else if (role == WindowRole::Dock) {
        // Dock reserves edge-aligned geometry; current default is bottom strip.
        d.x = a.x;
        d.w = a.w;
        d.y = (a.h > d.h) ? (a.y + a.h - d.h) : a.y;
    } else {
        // First normal window centered; subsequent windows cascade.
        if (g_auto_place_counter == 0) {
            d.x = a.x + ((a.w > d.w) ? ((a.w - d.w) / 2) : 0);
            d.y = a.y + ((a.h > d.h) ? ((a.h - d.h) / 3) : 0);
        } else {
            const uint32_t dx = 28;
            const uint32_t dy = 20;
            const uint32_t spanX = (a.w > d.w) ? (a.w - d.w) : 0;
            const uint32_t spanY = (a.h > d.h) ? (a.h - d.h) : 0;
            const uint32_t offX = (spanX == 0) ? 0 : ((g_auto_place_counter * dx) % (spanX + 1));
            const uint32_t offY = (spanY == 0) ? 0 : ((g_auto_place_counter * dy) % (spanY + 1));
            d.x = a.x + offX;
            d.y = a.y + offY;
        }

        // Reduce overlap among normal windows by searching near preferred spot.
        placeWindowMinOverlap(d, d.x, d.y);
    }

    ++g_auto_place_counter;
    clampWindowToArea(d);
}

static void pushEvent(UIEventType t, uint32_t wid, uint32_t x=0, uint32_t y=0) {
    if (g_evt_count >= 64) return; // drop when full (simple policy)
    uint32_t idx = g_evt_tail;
    g_events[idx].type = t;
    g_events[idx].windowId = wid;
    g_events[idx].x = x;
    g_events[idx].y = y;
    g_evt_tail = (g_evt_tail + 1) & 63u;
    ++g_evt_count;
}

bool Init() {
    g_count = 0; g_nextId = 1;
    for (uint32_t i=0;i<16;++i) { g_zorder[i]=i; g_title_owner[i]=0; }
    g_focused_window = 0;
    g_auto_place_counter = 0;
    g_has_work_area = false;
    return true;
}

void SetWorkArea(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) {
        ResetWorkArea();
        return;
    }
    g_work_area.x = x;
    g_work_area.y = y;
    g_work_area.w = w;
    g_work_area.h = h;
    g_has_work_area = true;
}

void ResetWorkArea() {
    g_has_work_area = false;
}

bool GetWorkArea(Rect& outArea) {
    outArea = effectiveWorkArea();
    return true;
}

uint32_t CreateWindowEx(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t bg, const char* title,
                        WindowRole role, uint32_t flags, uint32_t parentWindowId) {
    if (g_count >= 16) return 0;

    if (parentWindowId && findIndexById(parentWindowId) < 0) parentWindowId = 0;

    WindowDesc d;
    d.x = x;
    d.y = y;
    d.w = w;
    d.h = h;
    d.bg = bg;
    d.title = title;

    // kAutoCoord delegates placement to the framework.
    if (x == kAutoCoord || y == kAutoCoord) {
        autoPlaceWindow(d, role, parentWindowId);
    } else {
        clampWindowToArea(d, flags);
    }

    UIWindow& win = g_windows[g_count++];
    win.id = g_nextId++;
    d.title = storeTitle(win.id, title);
    win.desc = d;
    win.flags = flags;
    win.state = WindowState::Normal;
    win.role = role;
    win.parentId = parentWindowId;
    win.restore.x = d.x; win.restore.y = d.y; win.restore.w = d.w; win.restore.h = d.h;
    win.needs_redraw = true;
    win.component = nullptr;
    // Put at top of z-order
    g_zorder[g_count - 1] = (g_count - 1);
    // Respect role-based layering (desktop widgets behind, docks in front).
    moveWindowToLayerTop((uint32_t)(g_count - 1));
    return win.id;
}

uint32_t CreateWindow(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t bg, const char* title, uint32_t flags) {
    return CreateWindowEx(x, y, w, h, bg, title, WindowRole::Normal, flags, 0);
}

uint32_t CreateDialogWindow(uint32_t parentWindowId,
                            uint32_t w, uint32_t h, uint32_t bg, const char* title,
                            uint32_t flags) {
    return CreateWindowEx(kAutoCoord, kAutoCoord, w, h, bg, title, WindowRole::Dialog, flags, parentWindowId);
}

void RenderAll() {
    for (uint32_t k = 0; k < g_count; ++k) {
        uint32_t idx = g_zorder[k];
        // Skip minimized windows; the taskbar will represent them
        if (g_windows[idx].state == WindowState::Minimized) continue;
        if (g_windows[idx].flags & WF_Frameless) {
            RenderFramelessWindow(g_windows[idx].desc);
        } else {
            Compositor::DrawWindow(g_windows[idx].desc, g_windows[idx].id == g_focused_window);
        }
    }
}

static int findIndexById(uint32_t id) {
    for (uint32_t i=0;i<g_count;++i) if (g_windows[i].id == id) return (int)i;
    return -1;
}

static TitleIconFn g_title_icon = nullptr;

void SetTitleIconProvider(TitleIconFn provider) { g_title_icon = provider; }

bool RenderWindowFrame(uint32_t windowId, uint8_t bodyOpacity) {
    int idx = findIndexById(windowId);
    if (idx < 0 || g_windows[idx].state == WindowState::Minimized) return false;
    if (g_windows[idx].flags & WF_Frameless) {
        RenderFramelessWindow(g_windows[idx].desc);
    } else {
        const WindowDesc& d = g_windows[idx].desc;
        // Icon at x+6, then the title 4 pixels after it
        const bool icon = g_title_icon && d.h >= TitleBarHeight() && d.w > 120 &&
                          g_title_icon(windowId, d.title, 0, 0, false);
        Compositor::DrawWindow(d, g_windows[idx].id == g_focused_window, bodyOpacity,
                               icon ? kTitleIconSize + 2u : 0u);
        if (icon) g_title_icon(windowId, d.title, d.x + 6u, d.y + (TitleBarHeight() - kTitleIconSize) / 2u, true);
    }
    return true;
}

static bool PointInRect(int x, int y, const Rect& r) {
    return (uint32_t)x >= r.x && (uint32_t)x < r.x + r.w &&
           (uint32_t)y >= r.y && (uint32_t)y < r.y + r.h;
}

static uint32_t WindowTitleBandHeight(const UIWindow& w) {
    if (w.flags & WF_Frameless) return 0u;
    const uint32_t th = TitleBarHeight();
    return (w.desc.h < th) ? w.desc.h : th;
}

static HitRegion DetectTitleBarButtonRegion(const UIWindow& w, int x, int y) {
    Rect rMin, rMax, rClose;
    GetStandardButtonRects(w.desc, rMin, rMax, rClose);
    if (PointInRect(x, y, rClose) && (w.flags & WF_Closable)) return HitRegion::ButtonClose;
    if (PointInRect(x, y, rMax) && (w.flags & WF_Maximizable)) return HitRegion::ButtonMax;
    if (PointInRect(x, y, rMin) && (w.flags & WF_Minimizable)) return HitRegion::ButtonMin;
    return HitRegion::None;
}

static HitRegion DetectResizeRegion(const WindowDesc& d, int x, int y) {
    const uint32_t bw = 4u;
    bool leftEdge = (uint32_t)x >= d.x && (uint32_t)x < d.x + bw;
    bool rightEdge = (uint32_t)x >= d.x + d.w - bw && (uint32_t)x < d.x + d.w;
    bool topEdge = (uint32_t)y >= d.y && (uint32_t)y < d.y + bw;
    bool bottomEdge = (uint32_t)y >= d.y + d.h - bw && (uint32_t)y < d.y + d.h;

    if (leftEdge && topEdge) return HitRegion::ResizeTopLeft;
    if (rightEdge && topEdge) return HitRegion::ResizeTopRight;
    if (leftEdge && bottomEdge) return HitRegion::ResizeBottomLeft;
    if (rightEdge && bottomEdge) return HitRegion::ResizeBottomRight;
    if (leftEdge) return HitRegion::ResizeLeft;
    if (rightEdge) return HitRegion::ResizeRight;
    if (topEdge) return HitRegion::ResizeTop;
    if (bottomEdge) return HitRegion::ResizeBottom;
    return HitRegion::None;
}

bool HitTest(int x, int y, uint32_t& outWindowId, bool& onTitleBar) {
    // Walk z-order from front to back
    for (int32_t k = (int32_t)g_count - 1; k >= 0; --k) {
        uint32_t idx = g_zorder[k];
        const UIWindow& w = g_windows[idx];
        if (w.state == WindowState::Minimized) continue;
        if (PointInRect(x, y, {w.desc.x, w.desc.y, w.desc.w, w.desc.h})) {
            outWindowId = w.id;
            uint32_t titleBandH = WindowTitleBandHeight(w);
            onTitleBar = (titleBandH != 0u) && ((uint32_t)y < w.desc.y + titleBandH);
            return true;
        }
    }
    return false;
}

// TitleBarHeight is defined inline in the header.

void GetStandardButtonRects(const WindowDesc& d, Rect& outMin, Rect& outMax, Rect& outClose) {
    const uint32_t th = TitleBarHeight();
    const uint32_t btnW = 18; // square buttons
    const uint32_t pad = 2;
    // Right to left: Close, Max, Min
    outClose.w = outMax.w = outMin.w = btnW;
    outClose.h = outMax.h = outMin.h = (d.h < th ? d.h : th);
    outClose.x = d.x + d.w - pad - btnW;
    outClose.y = d.y;
    outMax.x = (outClose.x >= btnW+pad ? outClose.x - (btnW+pad) : outClose.x);
    outMax.y = d.y;
    outMin.x = (outMax.x >= btnW+pad ? outMax.x - (btnW+pad) : outMax.x);
    outMin.y = d.y;
}

bool HitTestDetailed(int x, int y, uint32_t& outWindowId, HitRegion& region) {
    region = HitRegion::None;
    uint32_t wid; bool onTitle;
    if (!HitTest(x, y, wid, onTitle)) return false;
    outWindowId = wid;
    int idx = findIndexById(wid);
    if (idx < 0) return false;
    const UIWindow& w = g_windows[idx];
    const auto& d = w.desc;
    if (w.flags & WF_Frameless) {
        region = HitRegion::Client;
        return true;
    }

    // Title bar buttons first.
    HitRegion buttonRegion = DetectTitleBarButtonRegion(w, x, y);
    if (buttonRegion != HitRegion::None) {
        region = buttonRegion;
        return true;
    }

    if (onTitle) { region = HitRegion::TitleBar; return true; }

    if (w.flags & WF_Resizable) {
        HitRegion resizeRegion = DetectResizeRegion(d, x, y);
        if (resizeRegion != HitRegion::None) {
            region = resizeRegion;
            return true;
        }
    }

    region = HitRegion::Client;
    return true;
}

// The focused window went away (closed or minimized): the keyboard goes to
// the topmost window still on screen that takes it, as on other desktops,
// instead of to no window. Utility, Dock and Desktop windows never take it.
static void focusTopmostAfterLoss() {
    g_focused_window = 0;
    for (uint32_t k = g_count; k-- > 0;) {
        UIWindow& w = g_windows[g_zorder[k]];
        if (w.state == WindowState::Minimized) continue;
        if (w.role != WindowRole::Normal && w.role != WindowRole::Dialog) continue;
        g_focused_window = w.id;
        w.needs_redraw = true;
        if (w.component) w.component->OnFocusChanged(true);
        pushEvent(UIEventType::WindowFocused, w.id);
        return;
    }
}

bool BringToFront(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    // Move to top but constrained by role layer policy; its dialogs follow
    // in their current order, so they stay in front of it.
    moveWindowToLayerTop((uint32_t)idx);
    uint32_t order[16];
    const uint32_t count = g_count;
    for (uint32_t k = 0; k < count; ++k) order[k] = g_zorder[k];
    for (uint32_t k = 0; k < count; ++k) {
        if (isDescendantOf(g_windows[order[k]], windowId)) moveWindowToLayerTop(order[k]);
    }
    // Focus stealing prevention: programmatic raises do not steal focus unless
    // this raise comes from direct user interaction.
    if (g_user_focus_interaction || g_focused_window == 0 || g_focused_window == windowId) {
        g_focused_window = windowId;
        g_windows[idx].needs_redraw = true;
        if (g_windows[idx].component) g_windows[idx].component->OnFocusChanged(true);
        pushEvent(UIEventType::WindowFocused, windowId);
    }
    return true;
}

bool IsFrontWindow(uint32_t windowId) {
    const int idx = findIndexById(windowId); if (idx < 0) return false;
    const uint8_t rank = zRoleRank(g_windows[idx].role);
    for (uint32_t k = (uint32_t)zPositionOf((uint32_t)idx) + 1; k < g_count; ++k) {
        const UIWindow& w = g_windows[g_zorder[k]];
        if (w.state == WindowState::Minimized || zRoleRank(w.role) > rank) continue;
        if (!isDescendantOf(w, windowId)) return false;
    }
    return true;
}

bool IsWindowOverlapped(uint32_t windowId) {
    const int idx = findIndexById(windowId); if (idx < 0) return false;
    const WindowDesc& d = g_windows[idx].desc;
    for (uint32_t k = (uint32_t)zPositionOf((uint32_t)idx) + 1; k < g_count; ++k) {
        const UIWindow& w = g_windows[g_zorder[k]];
        if (w.state != WindowState::Minimized && rectOverlapArea(w.desc, d) != 0) return true;
    }
    return false;
}

bool SetWindowPos(uint32_t windowId, uint32_t nx, uint32_t ny) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    g_windows[idx].desc.x = nx;
    g_windows[idx].desc.y = ny;
    clampWindowToArea(g_windows[idx].desc, g_windows[idx].flags);
    g_windows[idx].needs_redraw = true;
    return true;
}

bool SetWindowSize(uint32_t windowId, uint32_t nw, uint32_t nh) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    g_windows[idx].desc.w = nw;
    g_windows[idx].desc.h = nh;
    clampWindowToArea(g_windows[idx].desc, g_windows[idx].flags);
    g_windows[idx].needs_redraw = true;
    if (g_windows[idx].component) {
        g_windows[idx].component->OnWindowResized(g_windows[idx].desc.w, g_windows[idx].desc.h);
    }
    return true;
}

bool GetWindowDesc(uint32_t windowId, kos::gfx::WindowDesc& outDesc) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    outDesc = g_windows[idx].desc; return true;
}

bool WindowNeedsRedraw(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    return g_windows[idx].needs_redraw;
}

bool ConsumeWindowNeedsRedraw(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    bool dirty = g_windows[idx].needs_redraw;
    g_windows[idx].needs_redraw = false;
    return dirty;
}

bool InvalidateWindow(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    g_windows[idx].needs_redraw = true;
    return true;
}

static volatile bool g_redraw_requested = true;

void RequestRedraw() { g_redraw_requested = true; }

bool ConsumeRedrawRequest() {
    bool r = g_redraw_requested;
    g_redraw_requested = false;
    return r;
}

bool SetWindowComponent(uint32_t windowId, class IUIComponent* component) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    g_windows[idx].component = component;
    g_windows[idx].needs_redraw = true;
    return true;
}

class IUIComponent* GetWindowComponent(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return nullptr;
    return g_windows[idx].component;
}

void SetFocusedWindow(uint32_t windowId) {
    // Validate
    int idx = findIndexById(windowId); if (idx < 0) return; g_focused_window = windowId;
}

uint32_t GetFocusedWindow() { return g_focused_window; }

bool CloseWindow(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return false;

    // Close transient children first so no orphan dialogs remain.
    while (true) {
        uint32_t childId = 0;
        for (uint32_t i = 0; i < g_count; ++i) {
            if (g_windows[i].parentId == windowId) {
                childId = g_windows[i].id;
                break;
            }
        }
        if (childId == 0) break;
        if (childId == windowId) break;
        CloseWindow(childId);
        idx = findIndexById(windowId);
        if (idx < 0) return true;
    }

    // Remove from arrays maintaining order
    // Find z-order position
    int zpos=-1; for (uint32_t k=0;k<g_count;++k) if (g_zorder[k]==(uint32_t)idx){zpos=(int)k;break;}
    if (zpos>=0){ for(uint32_t k=(uint32_t)zpos;k+1<g_count;++k) g_zorder[k]=g_zorder[k+1]; }
    // Shift window array left
    for (uint32_t i=(uint32_t)idx;i+1<g_count;++i) g_windows[i]=g_windows[i+1];
    --g_count;
    releaseTitle(windowId);
    // Fix z-order indices referencing shifted windows
    for (uint32_t k=0;k<g_count;++k) if (g_zorder[k]>(uint32_t)idx) --g_zorder[k];
    const bool hadFocus = (g_focused_window == windowId);
    pushEvent(UIEventType::WindowClosed, windowId);
    if (hadFocus) focusTopmostAfterLoss();
    return true;
}

bool MinimizeWindow(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    if (!(g_windows[idx].flags & WF_Minimizable)) return false;
    g_windows[idx].state = WindowState::Minimized;
    g_windows[idx].needs_redraw = true;
    if (g_windows[idx].component) g_windows[idx].component->OnVisibilityChanged(false);
    const bool hadFocus = (g_focused_window == windowId);
    pushEvent(UIEventType::WindowMinimized, windowId);
    if (hadFocus) focusTopmostAfterLoss();
    return true;
}

bool ToggleMaximize(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    if (!(g_windows[idx].flags & WF_Maximizable)) return false;
    auto& w = g_windows[idx];
    if (w.state == WindowState::Maximized) {
        // Restore
        w.desc.x = w.restore.x; w.desc.y = w.restore.y; w.desc.w = w.restore.w; w.desc.h = w.restore.h;
        clampWindowToArea(w.desc, w.flags);
        w.state = WindowState::Normal;
        w.needs_redraw = true;
        pushEvent(UIEventType::WindowRestored, windowId);
    } else if (w.state == WindowState::Normal) {
        // Save and maximize to full screen (keeping title bar visible)
        w.restore.x = w.desc.x; w.restore.y = w.desc.y; w.restore.w = w.desc.w; w.restore.h = w.desc.h;
        Rect a = effectiveWorkArea();
        w.desc.x = a.x; w.desc.y = a.y; w.desc.w = a.w; w.desc.h = a.h;
        w.state = WindowState::Maximized;
        w.needs_redraw = true;
        pushEvent(UIEventType::WindowMaximized, windowId);
    } else if (w.state == WindowState::Minimized) {
        // From minimized to maximized: treat as restore+maximize
        w.state = WindowState::Normal; // intermediate
        return ToggleMaximize(windowId);
    }
    return true;
}

WindowState GetWindowState(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return WindowState::Normal;
    return g_windows[idx].state;
}

uint32_t GetWindowFlags(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return 0;
    return g_windows[idx].flags;
}

bool RestoreWindow(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return false;
    if (g_windows[idx].state == WindowState::Minimized) {
        g_windows[idx].state = WindowState::Normal;
        g_windows[idx].needs_redraw = true;
        if (g_windows[idx].component) g_windows[idx].component->OnVisibilityChanged(true);
        pushEvent(UIEventType::WindowRestored, windowId);
        return true;
    }
    return false;
}

uint32_t GetWindowCount() { return g_count; }

bool GetWindowAt(uint32_t index, uint32_t& outId, WindowDesc& outDesc, WindowState& outState, uint32_t& outFlags) {
    if (index >= g_count) return false;
    uint32_t idx = g_zorder[index]; // return in z-order (back..front)
    outId = g_windows[idx].id;
    outDesc = g_windows[idx].desc;
    outState = g_windows[idx].state;
    outFlags = g_windows[idx].flags;
    return true;
}

static bool IsResizeRegion(HitRegion hr) {
    switch (hr) {
        case HitRegion::ResizeLeft:
        case HitRegion::ResizeRight:
        case HitRegion::ResizeTop:
        case HitRegion::ResizeBottom:
        case HitRegion::ResizeTopLeft:
        case HitRegion::ResizeTopRight:
        case HitRegion::ResizeBottomLeft:
        case HitRegion::ResizeBottomRight:
            return true;
        default:
            return false;
    }
}

static void EndInteractions() {
    g_dragging = false;
    g_dragWin = 0;
    g_resizing = false;
    g_resizeWin = 0;
    g_resizeRegion = HitRegion::None;
}

static int ClampInt(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void ClampDragPosition(int& nx, int& ny, const Rect& a, const WindowDesc& d) {
    int minX = (int)a.x;
    int minY = (int)a.y;
    int maxX = (int)(a.x + a.w - d.w);
    int maxY = (int)(a.y + a.h - d.h);
    nx = ClampInt(nx, minX, maxX);
    ny = ClampInt(ny, minY, maxY);
}

static void ClampLeftResize(int& nx, int& nw, int x, int w, const Rect& a, int minW) {
    if (nx < (int)a.x) nx = (int)a.x;
    nw = (x + w) - nx;
    if (nw < minW) {
        nx = x + w - minW;
        nw = minW;
    }
}

static void ClampTopResize(int& ny, int& nh, int y, int h, const Rect& a, int minH) {
    if (ny < (int)a.y) ny = (int)a.y;
    nh = (y + h) - ny;
    if (nh < minH) {
        ny = y + h - minH;
        nh = minH;
    }
}

static int ClampRightResizeWidth(int nw, int x, const Rect& a, int minW) {
    if (nw < minW) nw = minW;
    if (x + nw > (int)(a.x + a.w)) nw = (int)(a.x + a.w) - x;
    return nw;
}

static int ClampBottomResizeHeight(int nh, int y, const Rect& a, int minH) {
    if (nh < minH) nh = minH;
    if (y + nh > (int)(a.y + a.h)) nh = (int)(a.y + a.h) - y;
    return nh;
}

static void UpdateDragInteraction(int mx, int my) {
    WindowDesc d;
    if (!GetWindowDesc(g_dragWin, d)) {
        EndInteractions();
        return;
    }

    Rect a = effectiveWorkArea();
    int nx = mx - g_dragOffX;
    int ny = my - g_dragOffY;
    ClampDragPosition(nx, ny, a, d);

    if ((uint32_t)nx != d.x || (uint32_t)ny != d.y) {
        SetWindowPos(g_dragWin, (uint32_t)nx, (uint32_t)ny);
        pushEvent(UIEventType::WindowMoved, g_dragWin, (uint32_t)nx, (uint32_t)ny);
    }
}

static void EmitResizeMove(uint32_t windowId, int x, int y, int w, int h) {
    SetWindowPos(windowId, (uint32_t)x, (uint32_t)y);
    SetWindowSize(windowId, (uint32_t)w, (uint32_t)h);
    pushEvent(UIEventType::WindowResized, windowId, (uint32_t)w, (uint32_t)h);
}

static void EmitResizeSize(uint32_t windowId, int w, int h) {
    SetWindowSize(windowId, (uint32_t)w, (uint32_t)h);
    pushEvent(UIEventType::WindowResized, windowId, (uint32_t)w, (uint32_t)h);
}

static void UpdateResizeInteraction(int mx, int my) {
    WindowDesc d;
    if (!GetWindowDesc(g_resizeWin, d)) {
        EndInteractions();
        return;
    }

    Rect a = effectiveWorkArea();
    int x = (int)d.x;
    int y = (int)d.y;
    int w = (int)d.w;
    int h = (int)d.h;
    const int minW = 100;
    const int minH = 60;

    switch (g_resizeRegion) {
        case HitRegion::ResizeLeft: {
            int nx = mx;
            int nw = 0;
            ClampLeftResize(nx, nw, x, w, a, minW);
            EmitResizeMove(g_resizeWin, nx, y, nw, h);
            break;
        }
        case HitRegion::ResizeRight: {
            int nw = mx - x;
            nw = ClampRightResizeWidth(nw, x, a, minW);
            EmitResizeSize(g_resizeWin, nw, h);
            break;
        }
        case HitRegion::ResizeTop: {
            int ny2 = my;
            int nh = 0;
            ClampTopResize(ny2, nh, y, h, a, minH);
            EmitResizeMove(g_resizeWin, x, ny2, w, nh);
            break;
        }
        case HitRegion::ResizeBottom: {
            int nh = my - y;
            nh = ClampBottomResizeHeight(nh, y, a, minH);
            EmitResizeSize(g_resizeWin, w, nh);
            break;
        }
        case HitRegion::ResizeTopLeft: {
            int nx = mx;
            int ny2 = my;
            int nw = 0;
            int nh = 0;
            ClampLeftResize(nx, nw, x, w, a, minW);
            ClampTopResize(ny2, nh, y, h, a, minH);
            EmitResizeMove(g_resizeWin, nx, ny2, nw, nh);
            break;
        }
        case HitRegion::ResizeTopRight: {
            int ny2 = my;
            int nw = mx - x;
            int nh = 0;
            nw = ClampRightResizeWidth(nw, x, a, minW);
            ClampTopResize(ny2, nh, y, h, a, minH);
            EmitResizeMove(g_resizeWin, x, ny2, nw, nh);
            break;
        }
        case HitRegion::ResizeBottomLeft: {
            int nx = mx;
            int nw = 0;
            int nh = my - y;
            ClampLeftResize(nx, nw, x, w, a, minW);
            nh = ClampBottomResizeHeight(nh, y, a, minH);
            EmitResizeMove(g_resizeWin, nx, y, nw, nh);
            break;
        }
        case HitRegion::ResizeBottomRight: {
            int nw = mx - x;
            int nh = my - y;
            nw = ClampRightResizeWidth(nw, x, a, minW);
            nh = ClampBottomResizeHeight(nh, y, a, minH);
            EmitResizeSize(g_resizeWin, nw, nh);
            break;
        }
        default:
            break;
    }
}

static bool TryBeginInteraction(int mx, int my) {
    uint32_t wid;
    HitRegion hr;
    if (!HitTestDetailed(mx, my, wid, hr)) return false;
    // Part of the desktop: a click there leaves the active window alone.
    if (GetWindowRole(wid) == WindowRole::Desktop) return false;

    g_user_focus_interaction = true;
    BringToFront(wid);
    g_user_focus_interaction = false;

    if (hr == HitRegion::ButtonClose) {
        IUIComponent* c = WindowRegistry::Instance().GetComponent(wid);
        if (c && c->OnCloseRequested()) return true;   // the owner closes it
        CloseWindow(wid);
        return true;
    }
    if (hr == HitRegion::ButtonMin) {
        MinimizeWindow(wid);
        return true;
    }
    if (hr == HitRegion::ButtonMax) {
        ToggleMaximize(wid);
        return true;
    }
    if (hr == HitRegion::TitleBar) {
        if (GetWindowState(wid) == WindowState::Minimized) {
            RestoreWindow(wid);
        }
        WindowDesc d;
        if (GetWindowDesc(wid, d)) {
            g_dragging = true;
            g_dragWin = wid;
            g_dragOffX = mx - (int)d.x;
            g_dragOffY = my - (int)d.y;
        }
        return false;
    }

    if (IsResizeRegion(hr)) {
        g_resizing = true;
        g_resizeWin = wid;
        g_resizeRegion = hr;
    }
    return false;
}

// Simplified interaction update (mouse-based). No taskbar logic here yet.
void UpdateInteractions() {
    int mx, my; uint8_t mb; kos::ui::GetMouseState(mx, my, mb);
    bool left = (mb & 1u) != 0;
    // A click acts once, when the button goes down. While it stays down the
    // window under the pointer may already be another one (the clicked one
    // was closed or minimized): it must not get the click too, nor a
    // maximize button toggle on every frame.
    static bool s_prev_left = false;
    const bool pressed = left && !s_prev_left;
    s_prev_left = left;
    // Begin interaction if not already moving/resizing
    if (!g_dragging && !g_resizing && pressed) {
        if (TryBeginInteraction(mx, my)) {
            return;
        }
    } else if (g_dragging && left) {
        UpdateDragInteraction(mx, my);
    } else if (g_resizing && left) {
        UpdateResizeInteraction(mx, my);
    } else if ((g_dragging || g_resizing) && !left) {
        EndInteractions();
    }
}

bool PollEvent(UIEvent& outEvent) {
    if (g_evt_count == 0) return false;
    uint32_t idx = g_evt_head;
    outEvent = g_events[idx];
    g_evt_head = (g_evt_head + 1) & 63u;
    --g_evt_count;
    return true;
}

WindowRole GetWindowRole(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return WindowRole::Normal;
    return g_windows[idx].role;
}

uint32_t GetWindowParent(uint32_t windowId) {
    int idx = findIndexById(windowId); if (idx < 0) return 0;
    return g_windows[idx].parentId;
}

}} // namespace
