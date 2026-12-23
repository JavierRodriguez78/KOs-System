// Route map window (see include/ui/route_map.hpp).
//
// The trace is written by the app's thread (traceroute) and drawn by the window
// manager's thread, so the shared state is only touched with interrupts off,
// and Render works on a snapshot.

#include <ui/route_map.hpp>
#include <ui/component.hpp>
#include <ui/framework.hpp>
#include <ui/theme.hpp>
#include <ui/window_registry.hpp>
#include <ui/world_map_data.hpp>
#include <graphics/compositor.hpp>
#include <graphics/framebuffer.hpp>
#include <graphics/font8x8_basic.hpp>
#include <kernel/globals.hpp>
#include <net/netstack.hpp>
#include <kos/user_net.h>

namespace kos { namespace ui { namespace routemap {

namespace {

using kos::gfx::Compositor;

constexpr uint32_t kMaxHops = 32;
constexpr uint32_t kRowsPerColumn = 15;

// Palette
constexpr uint32_t kOcean   = 0xFF0B1422u;
constexpr uint32_t kGrid    = 0xFF14223Au;
constexpr uint32_t kLand    = 0xFF2B3A50u;
constexpr uint32_t kRoute   = 0xFFF59E0Bu;
constexpr uint32_t kOutline = 0xFF05080Du;
constexpr uint32_t kOrigin  = 0xFF34D399u;     // this machine

struct Hop {
    uint32_t ttl, ip, rtt_us;
    int32_t status;
    kos_geo_t geo;
};

struct State {
    char host[48];
    uint32_t dst;
    uint32_t count;
    bool done, reached, tracked, locate;
    uint32_t geo_next;
    bool origin_asked;          // the origin's lookup ran (located or not)
    kos_geo_t origin;           // this machine: its public address's country
    Hop hops[kMaxHops];
};

State g_state;            // written by the app thread
State g_snap;             // copied by the render thread
volatile bool g_open_request = false;
uint32_t g_window = 0;
uint32_t g_generation = 0;

struct IrqGuard {
    uint32_t flags;
    IrqGuard() { asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory"); }
    ~IrqGuard() { if (flags & 0x200) asm volatile("sti" ::: "memory"); }
};

// ------------------------------------------------------------- text helpers

void DrawText(uint32_t x, uint32_t y, const char* s, uint32_t fg) {
    for (uint32_t i = 0; s[i]; ++i) {
        char c = s[i];
        if (c < 32 || c > 127) c = '?';
        Compositor::DrawGlyph8x8(x + i * 8u + 1u, y + 1u, kos::gfx::kFont8x8Basic[c - 32], kOutline, 0);
        Compositor::DrawGlyph8x8(x + i * 8u, y, kos::gfx::kFont8x8Basic[c - 32], fg, 0);
    }
}

struct Buf {
    char s[96];
    uint32_t n = 0;
    Buf() { s[0] = 0; }
    Buf& str(const char* t) { while (t && *t && n + 1 < sizeof(s)) s[n++] = *t++; s[n] = 0; return *this; }
    Buf& chr(char c) { if (n + 1 < sizeof(s)) s[n++] = c; s[n] = 0; return *this; }
    Buf& num(uint32_t v, uint32_t min_digits = 1) {
        char t[12]; uint32_t k = 0;
        do { t[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
        while (k < min_digits) t[k++] = '0';
        while (k) chr(t[--k]);
        return *this;
    }
    Buf& ip(uint32_t a) {
        for (int sh = 24; sh >= 0; sh -= 8) { num((a >> sh) & 0xFF); if (sh) chr('.'); }
        return *this;
    }
    Buf& pad(uint32_t col) { while (n < col) chr(' '); return *this; }
};

// ------------------------------------------------------------- drawing

void Disc(int32_t x, int32_t y, int32_t r, uint32_t color) {
    for (int32_t dy = -r; dy <= r; ++dy) {
        int32_t w = 0;
        while ((w + 1) * (w + 1) + dy * dy <= r * r) ++w;
        if (x - w < 0 || y + dy < 0) continue;
        Compositor::FillRect((uint32_t)(x - w), (uint32_t)(y + dy), (uint32_t)(2 * w + 1), 1u, color);
    }
}

void Line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color) {
    int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int32_t dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int32_t err = dx + dy;
    for (;;) {
        if (x0 >= 0 && y0 >= 0) Compositor::FillRect((uint32_t)x0, (uint32_t)y0, 2u, 2u, color);
        if (x0 == x1 && y0 == y1) break;
        int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

struct MapRect { uint32_t x, y, w, h; };

void DrawWorld(const MapRect& m) {
    using namespace kos::ui::worldmap;
    Compositor::FillRect(m.x, m.y, m.w, m.h, kOcean);
    // Graticule every 30 degrees
    for (int32_t lon = -150; lon < 180; lon += 30)
        Compositor::FillRect(m.x + (uint32_t)((lon + 180) * (int32_t)m.w / 360), m.y, 1u, m.h, kGrid);
    for (int32_t lat = 60; lat >= -30; lat -= 30)
        Compositor::FillRect(m.x, m.y + (uint32_t)((kLatTopX100 - lat * 100) * (int32_t)m.h / (kLatTopX100 - kLatBottomX100)),
                             m.w, 1u, kGrid);
    // Land, row by row from the run-length mask
    for (uint32_t y = 0; y < m.h; ++y) {
        const uint32_t r = y * kRows / m.h;
        for (uint32_t i = kRowStart[r]; i < kRowStart[r + 1]; ++i) {
            uint32_t x0 = kRuns[i].start * m.w / kCols;
            uint32_t x1 = (kRuns[i].start + kRuns[i].len) * m.w / kCols;
            if (x1 <= x0) x1 = x0 + 1;
            Compositor::FillRect(m.x + x0, m.y + y, x1 - x0, 1u, kLand);
        }
    }
}

bool Project(const MapRect& m, int16_t lat, int16_t lon, int32_t& px, int32_t& py) {
    using namespace kos::ui::worldmap;
    int32_t la = lat, lo = lon;
    if (la > kLatTopX100) la = kLatTopX100;
    if (la < kLatBottomX100) la = kLatBottomX100;
    px = (int32_t)m.x + (lo + 18000) * (int32_t)m.w / 36000;
    py = (int32_t)m.y + (kLatTopX100 - la) * (int32_t)m.h / (kLatTopX100 - kLatBottomX100);
    return true;
}

// Several hops in one country share a point: spread them on a ring around
// it (16 directions, x100, clockwise from east; screen y grows downwards).
const int8_t kDirX[16] = {100, 92, 71, 38, 0, -38, -71, -92, -100, -92, -71, -38, 0, 38, 71, 92};
const int8_t kDirY[16] = {0, 38, 71, 92, 100, 92, 71, 38, 0, -38, -71, -92, -100, -92, -71, -38};

class RouteMapComponent : public IUIComponent {
public:
    uint32_t GetWindowId() const override { return window_; }
    const char* GetName() const override { return "RouteMap"; }
    bool OnInputEvent(const kos::input::InputEvent&) override { return false; }
    void Bind(uint32_t id) { window_ = id; }
    void Render() override;
private:
    uint32_t window_ = 0;
};

RouteMapComponent g_component;

void RouteMapComponent::Render() {
    kos::gfx::WindowDesc d;
    if (!window_ || !kos::ui::GetWindowDesc(window_, d)) return;
    { IrqGuard g; g_snap = g_state; }
    const State& s = g_snap;

    const uint32_t tb = kos::ui::TitleBarHeight();
    const uint32_t cx = d.x + 1, cy = d.y + tb + 1;
    const uint32_t cw = d.w > 2 ? d.w - 2 : 0;
    const uint32_t ch = d.h > tb + 2 ? d.h - tb - 2 : 0;
    Compositor::FillRect(cx, cy, cw, ch, theme::kSurface);
    const uint32_t pad = 6;
    if (cw < 2 * pad + 64 || ch < 80) return;

    // Header: destination and progress
    {
        Buf b;
        b.str("Route to ").str(s.host).str(" (").ip(s.dst).chr(')');
        DrawText(cx + pad, cy + 5, b.s, theme::kTextPrimary);
        Buf st;
        uint32_t color = theme::kWarn;
        if (!s.done) st.str("tracing... ").num(s.count).str(" hops");
        else if (s.reached) { st.str("reached in ").num(s.count).str(" hops"); color = theme::kOk; }
        else { st.str("not reached (").num(s.count).str(" hops)"); color = theme::kDanger; }
        const uint32_t w = st.n * 8u;
        if (cw > w + 2 * pad) DrawText(cx + cw - pad - w, cy + 5, st.s, color);
    }

    // Map, scaled to the width and leaving room for the hop table
    const uint32_t tableH = 14 + kRowsPerColumn * 11;
    MapRect m;
    m.w = cw - 2 * pad;
    m.h = m.w * worldmap::kRows / worldmap::kCols;
    const uint32_t top = cy + 20;
    const uint32_t avail = (ch > 20 + 8 + tableH + 4) ? ch - 20 - 8 - tableH - 4 : 0;
    if (m.h > avail) { m.h = avail; m.w = m.h * worldmap::kCols / worldmap::kRows; }
    m.x = cx + (cw - m.w) / 2;
    m.y = top;
    if (m.h >= 40) {
        DrawWorld(m);
        if (s.tracked)
            DrawText(m.x + 6, m.y + 6, s.locate ? "Public hop countries via Team Cymru DNS (approx.)"
                                              : "Geolocation off (--no-geo)", theme::kTextSecondary);

        int32_t px[kMaxHops], py[kMaxHops], bx[kMaxHops], by[kMaxHops];
        int32_t lxo[kMaxHops], lyo[kMaxHops];   // label offset from the marker
        bool has[kMaxHops];
        // The origin: where the trace starts. Hops in the LAN in front of
        // it (private addresses) are shown around it
        int32_t ox = 0, oy = 0;
        const bool origin = s.origin.located;
        if (origin) Project(m, s.origin.lat, s.origin.lon, ox, oy);
        for (uint32_t i = 0; i < s.count; ++i) {
            const kos_geo_t& g = s.hops[i].geo;
            has[i] = s.hops[i].ip != 0 && (g.located || (origin && g.kind == KOS_GEO_PRIVATE));
            if (!has[i]) continue;
            if (g.located) Project(m, g.lat, g.lon, bx[i], by[i]);
            else { bx[i] = ox; by[i] = oy; }
        }
        for (uint32_t i = 0; i < s.count; ++i) {
            if (!has[i]) continue;
            uint32_t k = 0, n = 0;                 // my index / size of my cluster
            for (uint32_t j = 0; j < s.count; ++j) {
                if (!has[j] || bx[j] != bx[i] || by[j] != by[i]) continue;
                if (j < i) ++k;
                ++n;
            }
            px[i] = bx[i]; py[i] = by[i];
            lxo[i] = 7; lyo[i] = -11;
            if (n > 1) {
                const uint32_t ring = (n > 16) ? 16 : n;
                const uint32_t dir = ((k % ring) * 16u / ring + 12u) % 16u; // start at north
                const int32_t r = 11 + (int32_t)ring + (int32_t)(k / 16) * 12;
                px[i] += kDirX[dir] * r / 100;
                py[i] += kDirY[dir] * r / 100;
                Buf t; t.num(s.hops[i].ttl);
                const int32_t tw = (int32_t)t.n * 8;
                lxo[i] = kDirX[dir] * 9 / 100 - (kDirX[dir] < -20 ? tw : (kDirX[dir] > 20 ? 0 : tw / 2));
                lyo[i] = kDirY[dir] * 9 / 100 - (kDirY[dir] < -20 ? 8 : (kDirY[dir] > 20 ? 0 : 4));
            }
        }
        // Country anchors of clusters
        for (uint32_t i = 0; i < s.count; ++i)
            if (has[i] && (px[i] != bx[i] || py[i] != by[i])) Disc(bx[i], by[i], 2, kRoute);
        // Path from the origin, then markers on top, then labels. A hop
        // without a location breaks the line: no route is invented across it
        int32_t lx = ox, ly = oy; bool have_last = origin;
        for (uint32_t i = 0; i < s.count; ++i) {
            if (!has[i]) { have_last = false; continue; }
            if (have_last) Line(lx, ly, px[i], py[i], kRoute);
            lx = px[i]; ly = py[i]; have_last = true;
        }
        if (origin) {
            Compositor::FillRect((uint32_t)(ox - 6), (uint32_t)(oy - 6), 13u, 13u, kOutline);
            Compositor::FillRect((uint32_t)(ox - 5), (uint32_t)(oy - 5), 11u, 11u, kOrigin);
        }
        for (uint32_t i = 0; i < s.count; ++i) {
            if (!has[i]) continue;
            const Hop& h = s.hops[i];
            const bool dest = (h.ip == s.dst && h.status == KOS_PING_REPLY);
            const uint32_t color = dest ? theme::kOk
                                 : (h.geo.kind == KOS_GEO_PRIVATE ? theme::kTextSecondary : theme::kAccentHover);
            Disc(px[i], py[i], 5, kOutline);
            Disc(px[i], py[i], 4, color);
        }
        for (uint32_t i = 0; i < s.count; ++i) {
            if (!has[i]) continue;
            Buf b; b.num(s.hops[i].ttl);
            DrawText((uint32_t)(px[i] + lxo[i]), (uint32_t)(py[i] + lyo[i]), b.s, theme::kTextPrimary);
        }
        if (origin) {
            Buf o; o.str("KOs");
            if (s.origin.cc[0]) o.chr(' ').str(s.origin.cc);
            // Left of the ring of hops that share its point
            int32_t ring = 0;
            for (uint32_t i = 0; i < s.count; ++i) {
                if (!has[i] || bx[i] != ox || by[i] != oy) continue;
                const int32_t dx = px[i] - ox, dy = py[i] - oy;
                const int32_t r = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
                if (r > ring) ring = r;
            }
            const int32_t at = ox - ring - 12 - (int32_t)o.n * 8;
            DrawText((uint32_t)(at > (int32_t)m.x ? at : (int32_t)m.x + 2), (uint32_t)(oy - 4), o.s, kOrigin);
        }
    }

    // Hop table: two columns of kRowsPerColumn rows
    const uint32_t ty = m.y + m.h + 8;
    const uint32_t colW = (cw - 2 * pad) / 2;
    {
        Buf hdr;
        hdr.str("HOP").pad(4).str("ADDRESS").pad(21).str("CC").pad(25).str("ASN").pad(39).str("RTT");
        for (uint32_t col = 0; col < 2; ++col) DrawText(cx + pad + col * colW, ty, hdr.s, theme::kTextMuted);
    }
    for (uint32_t i = 0; i < s.count && i < 2 * kRowsPerColumn; ++i) {
        const Hop& h = s.hops[i];
        const uint32_t x = cx + pad + (i / kRowsPerColumn) * colW;
        const uint32_t y = ty + 14 + (i % kRowsPerColumn) * 11;
        Buf b;
        if (h.ttl < 10) b.chr(' ');
        b.num(h.ttl).pad(4);
        uint32_t color = theme::kTextPrimary;
        if (h.ip == 0) {
            b.str("*");
            color = theme::kTextMuted;
        } else {
            b.ip(h.ip).pad(21);
            if (h.geo.kind == KOS_GEO_PRIVATE) b.str("LAN");
            else if (h.geo.cc[0]) b.str(h.geo.cc);
            else b.str("--");
            b.pad(25);
            if (h.geo.asn) b.str("AS").num(h.geo.asn);
            b.pad(34);
            const uint32_t ms = h.rtt_us / 1000u, frac = (h.rtt_us % 1000u) / 10u;
            Buf t; t.num(ms).chr('.').num(frac, 2).str(" ms");
            b.pad(t.n + 34 < 42 ? 42 - t.n : 34).str(t.s);
            if (h.ip == s.dst && h.status == KOS_PING_REPLY) color = theme::kOk;
            else if (h.status == KOS_PING_UNREACHABLE) color = theme::kDanger;
        }
        DrawText(x, y, b.s, color);
    }
}

void request_redraw() {
    kos::ui::RequestRedraw();
}

bool graphics_desktop() {
    return kos::g_display_mode == kos::kernel::DisplayMode::Graphics && kos::gfx::IsAvailable();
}

} // namespace

static uint32_t open_route(const char* host, uint32_t dst_ip, bool tracked, bool locate) {
    if (!graphics_desktop()) return 0;
    uint32_t token;
    {
        IrqGuard g;
        uint32_t i = 0;
        for (; host && host[i] && i + 1 < sizeof(g_state.host); ++i) g_state.host[i] = host[i];
        g_state.host[i] = 0;
        g_state.dst = dst_ip;
        g_state.count = 0;
        g_state.done = false;
        g_state.reached = false;
        g_state.tracked = tracked;
        g_state.locate = locate;
        g_state.geo_next = 0;
        g_state.origin_asked = false;
        for (uint32_t k = 0; k < sizeof(g_state.origin); ++k) ((uint8_t*)&g_state.origin)[k] = 0;
        if (++g_generation == 0) ++g_generation;
        token = g_generation;
        g_open_request = true;
    }
    request_redraw();
    return token;
}

bool Open(const char* host, uint32_t dst_ip) { return open_route(host, dst_ip, false, false) != 0; }

uint32_t OpenTracked(const char* host, uint32_t dst_ip, bool locate) {
    return open_route(host, dst_ip, true, locate);
}

void RecordTrackedHop(uint32_t token, uint8_t ttl, const kos_ping_result_t& reply) {
    {
        IrqGuard guard;
        if (!token || token != g_generation || !g_state.tracked || g_state.done) return;
        if (ttl == 1 && g_state.count == 1) {
            // The first UDP probe supersedes the provisional ICMP result.
            g_state.hops[0] = {ttl, reply.from_ip, reply.rtt_us, reply.status, {}};
        } else {
            if (ttl != g_state.count + 1 || g_state.count >= KOS_USER_TRACE_MAX) return;
            g_state.hops[g_state.count++] = {ttl, reply.from_ip, reply.rtt_us, reply.status, {}};
        }
        g_state.reached = reply.status == KOS_PING_REPLY && reply.from_ip == g_state.dst;
    }
    request_redraw();
}

void FinishTracked(uint32_t token) {
    {
        IrqGuard guard;
        if (!token || token != g_generation || !g_state.tracked) return;
        g_state.done = true;
    }
    request_redraw();
}

void ServiceGeo() {
    uint32_t generation = 0, index = 0, ip = 0;
    bool origin = false;
    {
        IrqGuard guard;
        // Wait for the final hop list; the tentative TTL=1 ICMP answer
        // may be replaced by UDP and must not be sent to a DNS provider.
        if (!g_state.tracked || !g_state.done || !g_state.locate) return;
        generation = g_generation;
        if (!g_state.origin_asked) {
            g_state.origin_asked = true;
            origin = true;
        } else {
            while (g_state.geo_next < g_state.count) {
                index = g_state.geo_next++;
                ip = g_state.hops[index].ip;
                if (ip) break;
            }
            if (!ip) return;
        }
    }
    kos_geo_t geo{};
    // The origin first: this network's public address and its country,
    // which the network worker keeps cached for the desktop's NET tile
    if (origin) kos::net::stack::GeoLookup(0, &geo);
    else kos::net::stack::GeoLookupHop(ip, geo);
    {
        IrqGuard guard;
        if (generation != g_generation) return;
        if (origin) g_state.origin = geo;
        else if (g_state.hops[index].ip == ip) g_state.hops[index].geo = geo;
        else return;
    }
    request_redraw();
}

void AddHop(uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status, const kos_geo_t* geo) {
    {
        IrqGuard g;
        if (g_state.tracked || g_state.count >= kMaxHops) return;
        Hop& h = g_state.hops[g_state.count++];
        h.ttl = ttl; h.ip = ip; h.rtt_us = rtt_us; h.status = status;
        if (geo) h.geo = *geo;
        else { for (uint32_t i = 0; i < sizeof(h.geo); ++i) ((uint8_t*)&h.geo)[i] = 0; }
    }
    request_redraw();
}

void Done(bool reached) {
    { IrqGuard g; if (g_state.tracked) return; g_state.done = true; g_state.reached = reached; }
    request_redraw();
}

void Service() {
    if (!g_open_request) return;
    g_open_request = false;

    const uint32_t focused = kos::ui::GetFocusedWindow();
    kos::gfx::WindowDesc d;
    if (g_window == 0 || !kos::ui::GetWindowDesc(g_window, d)) {
        WindowRegistry& reg = WindowRegistry::Instance();
        if (g_window) (void)reg.UnregisterComponent(g_window);
        const auto& fb = kos::gfx::GetInfo();
        uint32_t w = 740, h = 520;
        if (w > fb.width - 16) w = fb.width - 16;
        const kos::gfx::Rect area = kos::ui::GetPlacementArea(h);
        if (h > area.h) h = area.h;
        const uint32_t x = area.x + (area.w > w + 8 ? area.w - w - 8 : 0);
        const uint32_t y = area.y + (area.h > h + 4 ? area.h - h - 4 : 0);
        g_window = kos::ui::CreateWindowEx(x, y, w, h, theme::kSurface, "Route map",
                                           WindowRole::Normal,
                                           WF_Resizable | WF_Minimizable | WF_Maximizable | WF_Closable);
        if (!g_window) return;
        g_component.Bind(g_window);
        (void)reg.RegisterComponent(&g_component, g_window);
        (void)kos::ui::SetWindowComponent(g_window, &g_component);
    } else {
        if (kos::ui::GetWindowState(g_window) == WindowState::Minimized) kos::ui::RestoreWindow(g_window);
        kos::ui::BringToFront(g_window);
    }
    // The map stays on top; the keyboard stays with the terminal that
    // launched the trace (Ctrl+C keeps working).
    if (focused && focused != g_window) kos::ui::SetFocusedWindow(focused);
    kos::ui::InvalidateWindow(g_window);
}

}}}
