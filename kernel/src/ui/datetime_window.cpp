// The desktop's "Date and Time" window. See include/ui/datetime_window.hpp.
#include <ui/datetime_window.hpp>
#include <ui/framework.hpp>
#include <ui/theme.hpp>
#include <input/event_queue.hpp>
#include <graphics/compositor.hpp>
#include <graphics/font8x8_basic.hpp>
#include <kernel/time_zone_config.hpp>
#include <lib/stdio.hpp>

namespace kos { namespace ui {

namespace tz = kos::kernel::tz;
using kos::gfx::Compositor;

namespace {

constexpr uint32_t kShadow = 0xFF0A0E15u;
constexpr uint32_t kFace = 0xFF1B2230u;
constexpr uint32_t kSecondHand = 0xFFEF5F57u;

const char* const kMonths[12] = { "January", "February", "March", "April", "May", "June", "July",
                                  "August", "September", "October", "November", "December" };
const char* const kDays[7] = { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" };

// sin(6k degrees) x 1000, k = 0..15
const int32_t kSin[16] = { 0, 105, 208, 309, 407, 500, 588, 669, 743, 809, 866, 914, 951, 978, 995, 1000 };

// Of the 60 positions of a dial, clockwise from 12
int32_t sin60(uint32_t i) {
    i %= 60;
    const uint32_t q = i / 15, k = i % 15;
    switch (q) {
        case 0: return kSin[k];
        case 1: return kSin[15 - k];
        case 2: return -kSin[k];
        default: return -kSin[15 - k];
    }
}
int32_t cos60(uint32_t i) { return sin60(i + 15); }

void text(uint32_t x, uint32_t y, const char* s, uint32_t fg, uint32_t scale = 1) {
    for (uint32_t i = 0; s[i]; ++i) {
        const char c = s[i] >= 32 && s[i] < 127 ? s[i] : '?';
        const uint8_t* g = kos::gfx::kFont8x8Basic[c - 32];
        const uint32_t gx = x + i * 8u * scale;
        if (scale == 1) {
            Compositor::DrawGlyph8x8(gx + 1u, y + 1u, g, kShadow, 0);
            Compositor::DrawGlyph8x8(gx, y, g, fg, 0);
            continue;
        }
        for (uint32_t row = 0; row < 8u; ++row)
            for (uint32_t col = 0; col < 8u; ++col)
                if (g[row] & (1u << col)) {
                    Compositor::FillRect(gx + col * scale + 1u, y + row * scale + 1u, scale, scale, kShadow);
                    Compositor::FillRect(gx + col * scale, y + row * scale, scale, scale, fg);
                }
    }
}

uint32_t len(const char* s) { uint32_t n = 0; while (s[n]) ++n; return n; }

// The kernel's snprintf has no zero padding: "07", "2026"
struct Digits {
    char s[8];
    Digits(uint32_t v, uint32_t width) {
        uint32_t n = 0;
        char tmp[8];
        do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < 7);
        while (n < width && n < 7) tmp[n++] = '0';
        for (uint32_t i = 0; i < n; ++i) s[i] = tmp[n - 1 - i];
        s[n] = 0;
    }
};

// HH:MM:SS
void hms(char* out, uint32_t size, uint32_t h, uint32_t m, uint32_t sec) {
    kos::sys::snprintf(out, size, "%s:%s:%s", Digits(h, 2).s, Digits(m, 2).s, Digits(sec, 2).s);
}

void centered(uint32_t cx, uint32_t y, const char* s, uint32_t fg, uint32_t scale = 1) {
    const uint32_t w = len(s) * 8u * scale;
    text(cx > w / 2u ? cx - w / 2u : 0u, y, s, fg, scale);
}

void disc(int32_t cx, int32_t cy, int32_t r, uint32_t color) {
    for (int32_t dy = -r; dy <= r; ++dy) {
        int32_t dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r) ++dx;
        if (cx - dx >= 0 && cy + dy >= 0) Compositor::FillRect((uint32_t)(cx - dx), (uint32_t)(cy + dy), (uint32_t)(2 * dx + 1), 1u, color);
    }
}

// A thick line, square dots along Bresenham's
void line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t thick, uint32_t color) {
    const int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    const int32_t dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int32_t err = dx + dy;
    const int32_t half = (int32_t)thick / 2;
    for (;;) {
        if (x0 - half >= 0 && y0 - half >= 0) Compositor::FillRect((uint32_t)(x0 - half), (uint32_t)(y0 - half), thick, thick, color);
        if (x0 == x1 && y0 == y1) break;
        const int32_t e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

// From the centre, at position `i` of 60, between radii r0 and r1 (in thousandths of r)
void spoke(int32_t cx, int32_t cy, int32_t r, uint32_t i, int32_t r0, int32_t r1, uint32_t thick, uint32_t color) {
    const int32_t s = sin60(i), c = cos60(i);
    line(cx + s * r * r0 / 1000000, cy - c * r * r0 / 1000000, cx + s * r * r1 / 1000000, cy - c * r * r1 / 1000000, thick, color);
}

void frame(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    Compositor::FillRect(x, y, w, 1u, color);
    Compositor::FillRect(x, y + h - 1u, w, 1u, color);
    Compositor::FillRect(x, y, 1u, h, color);
    Compositor::FillRect(x + w - 1u, y, 1u, h, color);
}

}  // namespace

bool DateTimeComponent::Box::In(uint32_t px, uint32_t py) const {
    return w && px >= x && px < x + w && py >= y && py < y + h;
}

void DateTimeComponent::DrawClock(uint32_t ux, uint32_t uy, uint32_t ur, uint32_t hour, uint32_t minute, uint32_t second) {
    const int32_t cx = (int32_t)ux, cy = (int32_t)uy, r = (int32_t)ur;
    disc(cx, cy, r, theme::kBorderStrong);
    disc(cx, cy, r - 3, kFace);
    for (uint32_t i = 0; i < 60; ++i) {
        const bool hour_mark = i % 5 == 0;
        spoke(cx, cy, r, i, hour_mark ? 820 : 890, 940, hour_mark ? 3u : 1u, hour_mark ? theme::kTextPrimary : theme::kTextMuted);
    }
    const uint32_t scale = r >= 110 ? 2u : 1u;
    for (uint32_t h = 1; h <= 12; ++h) {
        char n[3];
        kos::sys::snprintf(n, sizeof n, "%u", h);
        const int32_t s = sin60(h * 5), c = cos60(h * 5);
        const int32_t nx = cx + s * r * 690 / 1000000, ny = cy - c * r * 690 / 1000000;
        const uint32_t w = len(n) * 8u * scale;
        text((uint32_t)(nx - (int32_t)w / 2), (uint32_t)(ny - 4 * (int32_t)scale), n, theme::kTextSecondary, scale);
    }
    // The hour hand moves on between the hours, one mark every 12 minutes
    spoke(cx, cy, r, (hour % 12) * 5 + minute / 12, -80, 500, 5u, theme::kTextPrimary);
    spoke(cx, cy, r, minute, -100, 760, 3u, theme::kTextPrimary);
    spoke(cx, cy, r, second, -180, 860, 1u, kSecondHand);
    disc(cx, cy, 5, theme::kAccent);
    disc(cx, cy, 2, kSecondHand);
}

void DateTimeComponent::DrawCalendar(uint32_t x, uint32_t y, uint32_t w, uint32_t h, int32_t year, uint32_t month, uint32_t today) {
    // Header: < Month Year >
    const uint32_t bw = 22u, bh = 18u;
    prev_month_ = { x, y, bw, bh };
    next_month_ = { x + w - bw, y, bw, bh };
    const Box* const months[] = { &prev_month_, &next_month_ };
    for (const Box* b : months) {
        Compositor::FillRect(b->x, b->y, b->w, b->h, theme::kSurfaceRaised);
        frame(b->x, b->y, b->w, b->h, theme::kBorder);
    }
    text(prev_month_.x + 7u, y + 5u, "<", theme::kTextPrimary);
    text(next_month_.x + 7u, y + 5u, ">", theme::kTextPrimary);
    char title[32];
    kos::sys::snprintf(title, sizeof title, "%s %u", kMonths[month - 1], (uint32_t)year);
    centered(x + w / 2u, y + 5u, title, theme::kTextPrimary);

    // The days of the week, Monday first, and six rows of days
    const uint32_t cellW = w / 7u, top = y + bh + 10u;
    const uint32_t cellH = h > bh + 50u ? (h - bh - 50u) / 6u : 14u;
    static const char* const kShort[7] = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };
    for (uint32_t d = 0; d < 7; ++d)
        centered(x + d * cellW + cellW / 2u, top, kShort[d], d >= 5 ? theme::kAccentHover : theme::kTextSecondary);
    Compositor::FillRect(x, top + 12u, w, 1u, theme::kBorder);
    const uint32_t first = tz::Weekday(year, month, 1), days = tz::DaysInMonth(year, month);
    for (uint32_t d = 1; d <= days; ++d) {
        const uint32_t at = first + d - 1, col = at % 7u, row = at / 7u;
        const uint32_t px = x + col * cellW, py = top + 18u + row * cellH;
        char n[3];
        kos::sys::snprintf(n, sizeof n, "%u", d);
        uint32_t fg = col >= 5 ? theme::kAccentHover : theme::kTextPrimary;
        if (d == today) {
            Compositor::FillRect(px + 2u, py, cellW - 4u, cellH - 2u, theme::kAccent);
            fg = 0xFFFFFFFFu;
        }
        centered(px + cellW / 2u, py + (cellH - 2u) / 2u - 4u, n, fg);
    }
}

void DateTimeComponent::ShiftMonth(int32_t delta) {
    int32_t m = (int32_t)view_month_ - 1 + delta;
    view_year_ += m < 0 ? -1 : m / 12;
    m = (m % 12 + 12) % 12;
    view_month_ = (uint32_t)m + 1;
}

void DateTimeComponent::Render() {
    const uint32_t wid = GetWindowId();
    kos::gfx::WindowDesc d;
    if (!wid || !kos::ui::GetWindowDesc(wid, d)) return;
    const bool frameless = (kos::ui::GetWindowFlags(wid) & kos::ui::WF_Frameless) != 0u;
    const uint32_t chrome = frameless ? 2u : kos::ui::TitleBarHeight() + 2u;
    const uint32_t cx = d.x + 1u, cy = d.y + (frameless ? 1u : kos::ui::TitleBarHeight() + 1u);
    const uint32_t cw = d.w > 2u ? d.w - 2u : 0u, ch = d.h > chrome ? d.h - chrome : 0u;
    Compositor::FillRect(cx, cy, cw, ch, theme::kSurface);
    if (cw < 300u || ch < 200u) {
        text(cx + 8u, cy + 8u, "Make the window larger", theme::kTextSecondary);
        return;
    }

    tz::Civil utc;
    const tz::Local now = tz::Now(&utc);
    const tz::Zone& zone = tz::ZoneAt(tz::CurrentZone());
    const tz::Civil& t = now.time;
    if (view_month_ == 0) { view_year_ = t.year; view_month_ = t.month; }

    // Left: the clock, and the time and date under it
    const uint32_t pad = 14u, zoneH = 44u;
    const uint32_t leftW = cw * 45u / 100u;
    const uint32_t textH = 40u;
    uint32_t r = (leftW - 2u * pad) / 2u;
    const uint32_t maxR = ch > zoneH + textH + 2u * pad ? (ch - zoneH - textH - 2u * pad) / 2u : 40u;
    if (r > maxR) r = maxR;
    if (r < 40u) r = 40u;
    const uint32_t clockX = cx + pad + (leftW - 2u * pad) / 2u, clockY = cy + pad + r;
    DrawClock(clockX, clockY, r, t.hour, t.minute, t.second);
    char buf[96];
    hms(buf, sizeof buf, t.hour, t.minute, t.second);
    centered(clockX, clockY + r + 8u, buf, theme::kTextPrimary, 2u);
    kos::sys::snprintf(buf, sizeof buf, "%s, %u %s %u", kDays[tz::Weekday(t.year, t.month, t.day)], t.day,
                       kMonths[t.month - 1], (uint32_t)t.year);
    centered(clockX, clockY + r + 30u, buf, theme::kTextSecondary);

    // Right: the calendar
    const uint32_t calX = cx + leftW + pad, calW = cw - leftW - 2u * pad;
    const uint32_t calH = ch - zoneH - 2u * pad - 22u;
    const bool this_month = view_year_ == t.year && view_month_ == t.month;
    DrawCalendar(calX, cy + pad, calW, calH, view_year_, view_month_, this_month ? t.day : 0u);
    today_shown_ = !this_month;
    today_ = {};
    if (!this_month) {
        today_ = { calX + calW / 2u - 28u, cy + pad + calH + 2u, 56u, 18u };
        Compositor::FillRect(today_.x, today_.y, today_.w, today_.h, theme::kSurfaceRaised);
        frame(today_.x, today_.y, today_.w, today_.h, theme::kBorder);
        centered(today_.x + today_.w / 2u, today_.y + 5u, "Today", theme::kTextPrimary);
    }

    // Bottom: the time zone, which the arrows change
    const uint32_t zy = cy + ch - zoneH;
    Compositor::FillRect(cx, zy, cw, 1u, theme::kBorder);
    Compositor::FillRect(cx, zy + 1u, cw, zoneH - 1u, 0xFF121822u);
    text(cx + pad, zy + 10u, "Time zone", theme::kTextSecondary);
    const uint32_t bx = cx + pad + 88u;
    prev_zone_ = { bx, zy + 6u, 22u, 16u };
    char off[16];
    tz::FormatOffset(now.offset_min, off, sizeof off);
    if (now.offset_min == 0) kos::sys::snprintf(off, sizeof off, "UTC+00:00");
    bool same = len(now.abbr) == len(zone.name);
    for (uint32_t i = 0; same && now.abbr[i]; ++i) same = now.abbr[i] == zone.name[i];
    const bool automatic = tz::IsAutomatic();
    kos::sys::snprintf(buf, sizeof buf, "%s%s  %s%s%s%s", automatic ? "Automatic: " : "", zone.name,
                       same ? "" : now.abbr, same ? "" : "  ", off, now.dst ? "  summer time" : "");
    next_zone_ = { bx + 26u, zy + 6u, 22u, 16u };            // fixed, whatever the name's length
    const Box* const zones[] = { &prev_zone_, &next_zone_ };
    for (const Box* b : zones) {
        Compositor::FillRect(b->x, b->y, b->w, b->h, theme::kSurfaceRaised);
        frame(b->x, b->y, b->w, b->h, theme::kBorder);
    }
    text(prev_zone_.x + 7u, prev_zone_.y + 4u, "<", theme::kTextPrimary);
    text(next_zone_.x + 7u, next_zone_.y + 4u, ">", theme::kTextPrimary);
    text(bx + 58u, zy + 10u, buf, theme::kTextPrimary);
    char clock[12];
    hms(clock, sizeof clock, utc.hour, utc.minute, utc.second);
    // Where the zone comes from
    char source[64];
    switch (tz::CurrentSource()) {
    case tz::ZoneSource::Host: kos::sys::snprintf(source, sizeof source, "the host's zone"); break;
    case tz::ZoneSource::Country:
        kos::sys::snprintf(source, sizeof source, "public address in %s%s", tz::DetectedCountry(),
                           tz::CountryApproximate() ? ", several zones" : "");
        break;
    case tz::ZoneSource::Utc: kos::sys::snprintf(source, sizeof source, "nothing detected yet"); break;
    default: kos::sys::snprintf(source, sizeof source, "chosen"); break;
    }
    kos::sys::snprintf(buf, sizeof buf, "UTC %s-%s-%s %s, from the RTC | %s%s%s", Digits(utc.year, 4).s,
                       Digits(utc.month, 2).s, Digits(utc.day, 2).s, clock, source,
                       zone_note_ ? "  " : "", zone_note_ ? zone_note_ : "");
    text(cx + pad, zy + 28u, buf, theme::kTextMuted);
}

bool DateTimeComponent::OnInputEvent(const input::InputEvent& event) {
    if (event.type != input::EventType::MousePress || event.mouse_data.changed_button != 1u) return false;
    uint32_t hit = 0;
    kos::ui::HitRegion region = kos::ui::HitRegion::None;
    if (!kos::ui::HitTestDetailed(event.mouse_data.x, event.mouse_data.y, hit, region) || hit != GetWindowId()) return false;
    const uint32_t x = (uint32_t)event.mouse_data.x, y = (uint32_t)event.mouse_data.y;
    bool handled = true;
    if (prev_month_.In(x, y)) ShiftMonth(-1);
    else if (next_month_.In(x, y)) ShiftMonth(1);
    else if (today_shown_ && today_.In(x, y)) view_month_ = 0;
    else if (prev_zone_.In(x, y) || next_zone_.In(x, y)) {
        // Automatic, then every zone of the table, round
        const int32_t n = (int32_t)tz::ZoneCount();
        const int32_t at = tz::IsAutomatic() ? -1 : (int32_t)tz::CurrentZone();
        int32_t next = prev_zone_.In(x, y) ? at - 1 : at + 1;
        if (next < -1) next = n - 1;
        if (next >= n) next = -1;
        const bool saved = next < 0 ? tz::SetAutomatic() : tz::SetZone((uint32_t)next);
        zone_note_ = saved ? nullptr : "(not saved)";
    } else {
        handled = false;
    }
    if (handled) {
        InvalidateContent();
        kos::ui::InvalidateWindow(GetWindowId());
    }
    return handled;
}

}}  // namespace kos::ui
