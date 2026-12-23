// The graphical login card (see include/ui/login_screen.hpp). From the top:
// the logo, the time and date, the user's avatar, the user chooser (or a
// user name field when no user is listed), the password field and the
// Sign In button; at the bottom the session chooser and the power buttons.
// Render() and OnPointerDown() place everything with the same Layout.
#include <ui/login_screen.hpp>
#include <ui/framework.hpp>
#include <services/user_service.hpp>
#include <graphics/framebuffer.hpp>
#include <console/logo.hpp>
#include <ui/theme.hpp>
#include <kernel/time_zone_config.hpp>

using namespace kos::ui;
using namespace kos::gfx;
using namespace kos::services;

uint32_t LoginScreen::s_win_id = 0;
bool     LoginScreen::s_ready = false;
bool     LoginScreen::s_authenticated = false;
char     LoginScreen::s_users[LoginScreen::kMaxListedUsers][32] = {{0}};
int      LoginScreen::s_user_count = 0;
int      LoginScreen::s_selected_user = -1;
char     LoginScreen::s_user[32] = {0};
int      LoginScreen::s_user_len = 0;
char     LoginScreen::s_pass[32] = {0};
int      LoginScreen::s_pass_len = 0;
bool     LoginScreen::s_focus_user = true;
uint8_t  LoginScreen::s_session_idx = 0;
char     LoginScreen::s_message[96] = {0};
bool     LoginScreen::s_message_ok = false;
bool     LoginScreen::s_user_menu_open = false;

namespace {

namespace theme = kos::ui::theme;

constexpr uint32_t kCard = theme::kSurface;
constexpr uint32_t kLogoW = 112, kLogoMaxH = 96;
constexpr uint32_t kFieldW = 232, kFieldH = 26;
constexpr uint32_t kRowH = 20;                 // a row of the user list
constexpr uint32_t kAvatarR = 28;
constexpr uint32_t kClockScale = 3;

// The logo over the card's colour, built on the first Render
uint32_t g_logo[kLogoW * kLogoMaxH];
uint32_t g_logo_h = 0;
bool g_logo_built = false;

struct Box {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    bool Has(int px, int py) const {
        return px >= 0 && py >= 0 && (uint32_t)px >= x && (uint32_t)px < x + w &&
               (uint32_t)py >= y && (uint32_t)py < y + h;
    }
};

struct Layout {
    uint32_t cx = 0;                 // the card's centre line
    uint32_t logoY = 0, clockY = 0, dateY = 0, dividerY = 0;
    uint32_t avatarY = 0;            // top of the avatar circle
    Box chooser, list, userField, passField, signIn;
    uint32_t messageY = 0, hintY = 0, footerY = 0;
    Box session, reboot, power;
};

Layout Place(const WindowDesc& d, bool listed, int users) {
    Layout l;
    l.cx = d.x + d.w / 2u;
    const uint32_t fieldX = l.cx - kFieldW / 2u;
    uint32_t y = d.y + 24;
    l.logoY = y;            y += (g_logo_h ? g_logo_h : kLogoMaxH) + 18;
    l.clockY = y;           y += 8 * kClockScale + 8;
    l.dateY = y;            y += 8 + 16;
    l.dividerY = y;         y += 18;
    l.avatarY = y;          y += 2 * kAvatarR + 14;
    if (listed) {
        l.chooser = Box{fieldX, y, kFieldW, kFieldH};
        y += kFieldH + 10;
    } else {
        l.userField = Box{fieldX, y, kFieldW, kFieldH};
        y += kFieldH + 10;
    }
    l.passField = Box{fieldX, y, kFieldW, kFieldH};   y += kFieldH + 12;
    l.signIn = Box{fieldX, y, kFieldW, kFieldH};      y += kFieldH + 12;
    l.messageY = y;
    const uint32_t rows = users > 0 ? (uint32_t)users : 1u;
    l.list = Box{fieldX, l.chooser.y + kFieldH + 2, kFieldW, rows * kRowH + 8};
    l.footerY = d.y + d.h - 42;
    l.hintY = l.footerY - 20;
    l.session = Box{d.x + 16, l.footerY + 12, 184, 20};
    l.power = Box{d.x + d.w - 16 - 24, l.footerY + 12, 24, 20};
    l.reboot = Box{l.power.x - 8 - 24, l.footerY + 12, 24, 20};
    return l;
}

uint32_t TextWidth(const char* text, uint32_t scale = 1) {
    uint32_t n = 0;
    while (text && text[n]) ++n;
    return n * 8u * scale;
}

void Text(uint32_t x, uint32_t y, const char* text, uint32_t fg) {
    for (uint32_t i = 0; text[i]; ++i) {
        char ch = text[i];
        if (ch < 32 || ch > 126) ch = '?';
        Compositor::DrawGlyph8x8(x + i * 8, y, kos::gfx::kFont8x8Basic[ch - 32], fg, 0);
    }
}

void Centred(uint32_t cx, uint32_t y, const char* text, uint32_t fg) {
    Text(cx - TextWidth(text) / 2u, y, text, fg);
}

// The 8x8 font drawn `scale` times bigger, each set bit a square
void TextScaled(uint32_t x, uint32_t y, const char* text, uint32_t fg, uint32_t scale) {
    for (uint32_t i = 0; text[i]; ++i) {
        char ch = text[i];
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[ch - 32];
        for (uint32_t r = 0; r < 8; ++r)
            for (uint32_t c = 0; c < 8; ++c)
                if (glyph[r] & (1u << c))
                    Compositor::FillRect(x + (i * 8 + c) * scale, y + r * scale, scale, scale, fg);
    }
}

// A filled circle of radius r centred at (cx, cy), one span per row
void Disc(uint32_t cx, uint32_t cy, uint32_t r, uint32_t color) {
    for (uint32_t dy = 0; dy < 2 * r; ++dy) {
        const int32_t oy = (int32_t)dy - (int32_t)r;
        // Half width: the largest w with w^2 + oy^2 <= r^2 (row centres)
        const int32_t yy = 2 * oy + 1;
        uint32_t w = 0;
        while ((int32_t)((2 * w + 1) * (2 * w + 1)) + yy * yy <= (int32_t)(4 * r * r)) ++w;
        if (w) Compositor::FillRect(cx - w, cy - r + dy, 2 * w, 1, color);
    }
}

void Frame(const Box& r, uint32_t color) {
    Compositor::FillRect(r.x, r.y, r.w, 1, color);
    Compositor::FillRect(r.x, r.y + r.h - 1, r.w, 1, color);
    Compositor::FillRect(r.x, r.y, 1, r.h, color);
    Compositor::FillRect(r.x + r.w - 1, r.y, 1, r.h, color);
}

void Field(const Box& r, bool focused) {
    Compositor::FillRect(r.x, r.y, r.w, r.h, theme::kSurfaceRaised);
    Frame(r, focused ? theme::kAccent : theme::kBorder);
    if (focused) Compositor::FillRect(r.x, r.y + r.h - 2, r.w, 2, theme::kAccent);
}

void AppendDec(char* out, int& pos, int value, int digits) {
    for (int i = digits - 1; i >= 0; --i) {
        int div = 1;
        for (int k = 0; k < i; ++k) div *= 10;
        out[pos++] = char('0' + (value / div) % 10);
    }
}

void Append(char* out, int& pos, const char* text) {
    while (*text) out[pos++] = *text++;
}

// 0 = Sunday (Sakamoto's method)
int Weekday(int y, int m, int d) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return (y + y / 4 - y / 100 + y / 400 + t[(m - 1) % 12] + d) % 7;
}

uint32_t AvatarColor(int user) {
    if (user == 0) return 0xFF2563EBu;
    if (user == 1) return 0xFF7C3AEDu;
    if (user > 1) return 0xFF0F766Eu;
    return 0xFF334155u;
}

char Upper(char c) { return (c >= 'a' && c <= 'z') ? char(c - 32) : c; }

}  // namespace

void LoginScreen::Initialize(uint32_t windowId) {
    s_win_id = windowId;
    s_ready = (s_win_id != 0);
    s_authenticated = false;
    s_user_len = 0;
    s_user[0] = 0;
    for (int i = 0; i < 32; ++i) s_pass[i] = 0;
    s_pass_len = 0;
    s_session_idx = 0;
    s_message[0] = 0;
    s_message_ok = false;
    s_user_menu_open = false;
    loadUsersFromService();
    // A listed user is chosen already: the password is what is typed
    s_focus_user = s_user_count == 0;
}

static inline void clampAppend(char* buf, int& len, int max, char c) {
    if (len < max - 1) { buf[len++] = c; buf[len] = 0; }
}

void LoginScreen::setMessage(const char* text, bool ok) {
    int i = 0;
    for (; text[i] && i < 95; ++i) s_message[i] = text[i];
    s_message[i] = 0;
    s_message_ok = ok;
}

void LoginScreen::selectUser(int idx) {
    if (idx < 0 || idx >= s_user_count) return;
    s_selected_user = idx;
    s_user_len = 0;
    while (s_users[idx][s_user_len] && s_user_len < 31) {
        s_user[s_user_len] = s_users[idx][s_user_len];
        ++s_user_len;
    }
    s_user[s_user_len] = 0;
}

void LoginScreen::loadUsersFromService() {
    s_user_count = 0;
    s_selected_user = -1;
    for (int i = 0; i < kMaxListedUsers; ++i) s_users[i][0] = 0;

    UserService* us = GetUserService();
    if (!us) return;
    int32_t n = us->UserCount();
    if (n < 0) n = 0;
    if (n > kMaxListedUsers) n = kMaxListedUsers;

    for (int32_t i = 0; i < n; ++i) {
        const User* u = us->UserAt(i);
        if (!u || u->locked) continue;
        int out = s_user_count;
        int j = 0;
        while (u->name[j] && j < 31) {
            s_users[out][j] = (char)u->name[j];
            ++j;
        }
        s_users[out][j] = 0;
        ++s_user_count;
    }

    if (s_user_count > 0) {
        selectUser(0);
    }
}

// With users listed, s_focus_user means the user chooser has the focus:
// Up and Down pick the user there (and anywhere), and what is typed goes to
// the password, which takes the focus. Tab moves between the two, so both
// "type the password, Enter" and "Tab, password, Enter" sign in.
void LoginScreen::OnKeyDown(int8_t c) {
    if (!s_ready || s_authenticated) return;
    const bool listed = s_selected_user >= 0 && s_selected_user < s_user_count;
    const uint8_t key = (uint8_t)c;
    if (c == 27) {                           // Esc closes the user list
        s_user_menu_open = false;
        return;
    }
    if (key == 0xF3 || key == 0xF4) {        // Up, Down: the other users
        if (!listed || s_user_count < 2) return;
        const int step = key == 0xF3 ? s_user_count - 1 : 1;
        selectUser((s_selected_user + step) % s_user_count);
        for (int i = 0; i < s_pass_len; ++i) s_pass[i] = 0;
        s_pass_len = 0;
        s_message[0] = 0;
        return;
    }
    if (c == '\n') {
        s_user_menu_open = false;
        (void)tryAuthenticate();
        return;
    }
    if (c == 0x09) {                         // Tab
        s_focus_user = !s_focus_user;
        s_user_menu_open = false;
        return;
    }
    if (c == ' ') {
        s_session_idx = (uint8_t)((s_session_idx + 1u) % 2u);
        return;
    }
    const bool typingUser = s_focus_user && !listed;
    if (c == '\b') {
        if (typingUser) { if (s_user_len > 0) s_user[--s_user_len] = 0; }
        else if (s_pass_len > 0) s_pass[--s_pass_len] = 0;
        return;
    }
    if (c >= 32 && c <= 126) {               // printable ASCII only
        if (typingUser) {
            clampAppend(s_user, s_user_len, 32, (char)c);
        } else {
            s_focus_user = false;
            s_user_menu_open = false;
            clampAppend(s_pass, s_pass_len, 32, (char)c);
        }
        s_message[0] = 0;                    // a new attempt
    }
}

bool LoginScreen::tryAuthenticate() {
    UserService* us = GetUserService();
    if (us && us->Authenticate((const int8_t*)s_user, (const int8_t*)s_pass)) {
        if (us->Login((const int8_t*)s_user, (const int8_t*)s_pass)) {
            s_authenticated = true;
            for (int i=0;i<s_pass_len;++i) s_pass[i] = 0;
            s_pass_len = 0;
            setMessage("Login successful", true);
            return true;
        }
        setMessage("Login failed", false);
        return false;
    }
    // A wrong password is typed again from the start
    for (int i = 0; i < s_pass_len; ++i) s_pass[i] = 0;
    s_pass_len = 0;
    setMessage("Invalid user name or password", false);
    return false;
}

bool LoginScreen::Authenticated() { return s_authenticated; }
const char* LoginScreen::Username() { return s_user; }

void LoginScreen::OnPointerDown(int x, int y) {
    if (!s_ready || s_authenticated) return;
    WindowDesc d;
    if (!kos::ui::GetWindowDesc(s_win_id, d)) return;
    const bool listed = s_selected_user >= 0 && s_selected_user < s_user_count;
    const Layout l = Place(d, listed, s_user_count);

    // The open list lies over the fields below the chooser: it goes first
    if (s_user_menu_open) {
        s_user_menu_open = false;
        if (l.list.Has(x, y)) {
            for (int i = 0; i < s_user_count; ++i) {
                const Box row{l.list.x + 4, l.list.y + 4 + (uint32_t)i * kRowH, l.list.w - 8, kRowH};
                if (!row.Has(x, y)) continue;
                if (i != s_selected_user) {
                    for (int k = 0; k < s_pass_len; ++k) s_pass[k] = 0;
                    s_pass_len = 0;
                }
                selectUser(i);
                s_focus_user = false;
                s_message[0] = 0;
            }
            return;
        }
        if (l.chooser.Has(x, y)) return;      // the chooser closes it again
    }

    if (listed && l.chooser.Has(x, y)) { s_user_menu_open = true; return; }
    if (!listed && l.userField.Has(x, y)) { s_focus_user = true; return; }
    if (l.passField.Has(x, y)) { s_focus_user = false; return; }
    if (l.signIn.Has(x, y)) { (void)tryAuthenticate(); return; }
    if (l.session.Has(x, y)) { s_session_idx = (uint8_t)((s_session_idx + 1u) % 2u); return; }
    if (l.reboot.Has(x, y) || l.power.Has(x, y)) {
        setMessage("Sign in as root to use power controls.", false);
        kos::ui::RequestRedraw();
        return;
    }
}

void LoginScreen::Render() {
    if (!s_ready) return;
    WindowDesc d;
    if (!kos::ui::GetWindowDesc(s_win_id, d)) return;
    if (!g_logo_built) {
        g_logo_h = kos::console::LogoOver(g_logo, kLogoW, kLogoMaxH, kCard);
        g_logo_built = true;
    }
    const bool listed = s_selected_user >= 0 && s_selected_user < s_user_count;
    const Layout l = Place(d, listed, s_user_count);

    // The card
    Compositor::DrawDropShadow(d.x, d.y, d.w, d.h);
    Compositor::FillRect(d.x, d.y, d.w, d.h, kCard);
    Compositor::FillRect(d.x, d.y, d.w, 3, theme::kAccent);
    Frame(Box{d.x, d.y, d.w, d.h}, theme::kBorder);

    // Logo; the picture's own colours, or the name if it could not be built
    if (g_logo_h) {
        Compositor::DrawImage(l.cx - kLogoW / 2u, l.logoY, kLogoW, g_logo_h, g_logo, kLogoW);
    } else {
        TextScaled(l.cx - TextWidth("KOS", 3) / 2u, l.logoY + 30, "KOS", theme::kAccent, 3);
    }

    // Time and date from the RTC, in the chosen zone
    {
        const kos::kernel::tz::Local now = kos::kernel::tz::Now();
        const auto& t = now.time;
        if (t.year != 0) {
            char clock[8]; int p = 0;
            AppendDec(clock, p, t.hour, 2); clock[p++] = ':'; AppendDec(clock, p, t.minute, 2);
            clock[p] = 0;
            TextScaled(l.cx - TextWidth(clock, kClockScale) / 2u, l.clockY, clock, 0xFFF1F5F9u, kClockScale);
            static const char* const kDays[] = {"Sunday", "Monday", "Tuesday", "Wednesday",
                                                "Thursday", "Friday", "Saturday"};
            static const char* const kMonths[] = {"January", "February", "March", "April", "May", "June", "July",
                                                  "August", "September", "October", "November", "December"};
            char date[40]; p = 0;
            const int month = (t.month >= 1 && t.month <= 12) ? t.month : 1;
            Append(date, p, kDays[Weekday(t.year, month, t.day)]);
            Append(date, p, ", ");
            AppendDec(date, p, t.day, t.day >= 10 ? 2 : 1);
            date[p++] = ' ';
            Append(date, p, kMonths[month - 1]);
            date[p++] = ' ';
            AppendDec(date, p, t.year, 4);
            date[p] = 0;
            Centred(l.cx, l.dateY, date, theme::kTextSecondary);
        }
    }

    Compositor::FillRect(d.x + 32, l.dividerY, d.w - 64, 1, theme::kBorder);

    // Avatar: initials in a coloured circle with a ring
    {
        const uint32_t acy = l.avatarY + kAvatarR;
        const uint32_t color = AvatarColor(listed ? s_selected_user : -1);
        Disc(l.cx, acy, kAvatarR + 2, theme::kBorderStrong);
        Disc(l.cx, acy, kAvatarR, color);
        const char* name = listed ? s_users[s_selected_user] : s_user;
        char initials[3] = {'?', 0, 0};
        if (name[0]) {
            initials[0] = Upper(name[0]);
            initials[1] = name[1] ? name[1] : 0;
        }
        TextScaled(l.cx - TextWidth(initials, 2) / 2u, acy - 8, initials, 0xFFFFFFFFu, 2);
    }

    // User: the chooser, or a field to type the name in
    if (listed) {
        const Box& r = l.chooser;
        Compositor::FillRect(r.x, r.y, r.w, r.h, s_user_menu_open ? theme::kSurfaceHover : theme::kSurfaceRaised);
        Frame(r, s_user_menu_open || s_focus_user ? theme::kAccent : theme::kBorder);
        if (s_focus_user) Compositor::FillRect(r.x, r.y + r.h - 2, r.w, 2, theme::kAccent);
        Centred(l.cx, r.y + 9, s_users[s_selected_user], theme::kTextPrimary);
        if (s_user_count > 1) Text(r.x + r.w - 18, r.y + 9, s_user_menu_open ? "^" : "v", theme::kTextSecondary);
    } else {
        const Box& r = l.userField;
        Field(r, s_focus_user);
        if (s_user_len) Text(r.x + 10, r.y + 9, s_user, theme::kTextPrimary);
        else Text(r.x + 13, r.y + 9, "User name", theme::kTextMuted);
        if (s_focus_user) Compositor::FillRect(r.x + 10 + (uint32_t)s_user_len * 8, r.y + 7, 2, 12, 0xFFFFFFFFu);
    }

    // Password, masked
    {
        const Box& r = l.passField;
        const bool focused = !s_focus_user;
        Field(r, focused);
        if (s_pass_len) {
            const int shown = s_pass_len < 27 ? s_pass_len : 27;
            for (int i = 0; i < shown; ++i) Disc(r.x + 14 + (uint32_t)i * 8, r.y + 13, 3, theme::kTextPrimary);
        } else {
            Text(r.x + 13, r.y + 9, "Password", theme::kTextMuted);
        }
        if (focused) {
            const uint32_t at = s_pass_len ? r.x + 10 + (uint32_t)(s_pass_len < 27 ? s_pass_len : 27) * 8 : r.x + 8;
            Compositor::FillRect(at, r.y + 7, 2, 12, 0xFFFFFFFFu);
        }
    }

    // Sign In
    {
        const Box& r = l.signIn;
        Compositor::FillGradientV(r.x, r.y, r.w, r.h, theme::kAccentHover, theme::kAccent);
        Centred(l.cx, r.y + 9, "Sign In", 0xFFFFFFFFu);
    }

    if (s_message[0]) Centred(l.cx, l.messageY, s_message, s_message_ok ? theme::kOk : theme::kTextError);

    const char* hint = !listed ? "Tab: next field   Enter: sign in"
                     : s_user_count > 1 ? "Up/Down: user   Enter: sign in" : "Enter: sign in";
    Centred(l.cx, l.hintY, hint, theme::kTextMuted);

    // Footer: session and power
    Compositor::FillRect(d.x + 1, l.footerY, d.w - 2, d.h - (l.footerY - d.y) - 1, 0xFF121822u);
    Compositor::FillRect(d.x + 1, l.footerY, d.w - 2, 1, theme::kBorder);
    {
        const Box& r = l.session;
        Compositor::FillRect(r.x, r.y, r.w, r.h, theme::kSurfaceRaised);
        Frame(r, theme::kBorder);
        Disc(r.x + 12, r.y + 10, 3, s_session_idx == 0 ? theme::kOk : theme::kWarn);
        Text(r.x + 22, r.y + 6, s_session_idx == 0 ? "KOS Desktop" : "Recovery", theme::kTextSecondary);
        Text(r.x + r.w - 16, r.y + 6, "v", theme::kTextMuted);
    }
    const uint32_t iconFg = theme::kTextSecondary;
    const Box buttons[] = {l.reboot, l.power};
    for (const Box& r : buttons) {
        Compositor::FillRect(r.x, r.y, r.w, r.h, theme::kSurfaceRaised);
        Frame(r, theme::kBorder);
    }
    {
        // Reboot: an open loop with an arrow tip
        const uint32_t x = l.reboot.x + 5, y = l.reboot.y + 4;
        Compositor::FillRect(x + 3, y + 2, 8, 1, iconFg);
        Compositor::FillRect(x + 3, y + 10, 8, 1, iconFg);
        Compositor::FillRect(x + 2, y + 3, 1, 7, iconFg);
        Compositor::FillRect(x + 11, y + 6, 1, 4, iconFg);
        Compositor::FillRect(x + 10, y, 1, 5, iconFg);
        Compositor::FillRect(x + 11, y + 1, 1, 3, iconFg);
        Compositor::FillRect(x + 12, y + 2, 1, 1, iconFg);
    }
    {
        // Power: a ring open at the top and a stem
        const uint32_t x = l.power.x + 6, y = l.power.y + 4;
        Compositor::FillRect(x + 2, y + 3, 1, 6, iconFg);
        Compositor::FillRect(x + 10, y + 3, 1, 6, iconFg);
        Compositor::FillRect(x + 3, y + 9, 7, 1, iconFg);
        Compositor::FillRect(x + 3, y + 2, 2, 1, iconFg);
        Compositor::FillRect(x + 8, y + 2, 2, 1, iconFg);
        Compositor::FillRect(x + 6, y, 1, 6, iconFg);
    }

    // The open user list, over everything below the chooser
    if (listed && s_user_menu_open) {
        const Box& r = l.list;
        Compositor::DrawDropShadow(r.x, r.y, r.w, r.h);
        Compositor::FillRect(r.x, r.y, r.w, r.h, theme::kSurfaceRaised);
        Frame(r, theme::kBorderStrong);
        for (int i = 0; i < s_user_count; ++i) {
            const uint32_t ry = r.y + 4 + (uint32_t)i * kRowH;
            const bool sel = i == s_selected_user;
            if (sel) Compositor::FillRect(r.x + 4, ry, r.w - 8, kRowH, theme::kTaskBtnFocused);
            Disc(r.x + 16, ry + kRowH / 2, 5, AvatarColor(i));
            Text(r.x + 28, ry + 6, s_users[i], sel ? 0xFFF1F5FBu : 0xFFD5DBE7u);
        }
    }
}
