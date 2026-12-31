#include <ui/desktop_icons.hpp>
#include <ui/framework.hpp>
#include <ui/theme.hpp>
#include <graphics/font8x8_basic.hpp>

using namespace kos::common;
using kos::gfx::Compositor;

namespace kos { namespace ui { namespace desktop_icons {

namespace {

constexpr int32_t kTile = 36;            // side of a picture
constexpr uint32_t kCellW = 88, kCellH = 62;
constexpr uint32_t kMargin = 4;
constexpr uint32_t kLabelChars = 10;     // per line, two lines
constexpr uint32_t kDoubleClickMs = 450; // as in the File Browser

// Columns the rounded corners leave out of the first (and last) rows
constexpr uint8_t kCorner[] = {6, 4, 3, 2, 1, 1};
constexpr int32_t kCornerRows = sizeof(kCorner);

enum class Picture : uint8_t {
    Letter, Terminal, Files, Ide, Processes, Top, Hardware, Report, Player, Browser, Clock, Logs
};

struct PictureName { const char* name; Picture picture; };
constexpr PictureName kPictures[] = {
    {"terminal", Picture::Terminal}, {"files", Picture::Files},       {"ide", Picture::Ide},
    {"process", Picture::Processes}, {"top", Picture::Top},           {"hardware", Picture::Hardware},
    {"report", Picture::Report},     {"player", Picture::Player},     {"browser", Picture::Browser},
    {"clock", Picture::Clock},       {"logs", Picture::Logs},
};

constexpr int32_t kDragStart = 4;        // pixels the pointer moves before an icon follows it
constexpr uint32_t kNameMax = 48, kCategoryMax = 24;

struct Icon {
    char name[kNameMax];
    char category[kCategoryMax];
    char lines[2][kLabelChars + 1];
    int32_t col, row;                    // its cell; -1 until Layout gives it one
    uint32_t x, y;                       // of the cell, on the screen
    uint32_t pixels[kTile * kTile];
};

Icon g_icons[kMaxIcons];
uint32_t g_count = 0;
uint32_t g_width = 0;
int32_t g_hover = -1, g_selected = -1, g_last_click = -1;
uint32_t g_last_click_ms = 0;
kos::gfx::Rect g_area{0, 0, 0, 0};
int32_t g_cols = 1, g_rows = 1;
// A press on an icon, and where the pointer is while it moves
int32_t g_drag = -1;
bool g_dragging = false;
int32_t g_press_x = 0, g_press_y = 0, g_drag_x = 0, g_drag_y = 0;

// Shapes are given in pixels of the tile and tested at 4x4 points per pixel,
// in eighths of a pixel, so that their edges come out smooth.
class Painter {
public:
    explicit Painter(uint32_t* pixels) : px_(pixels) {}

    void Background(uint32_t top, uint32_t bottom) {
        for (int32_t y = 0; y < kTile; ++y)
            for (int32_t x = 0; x < kTile; ++x)
                px_[y * kTile + x] = Mix(top, bottom, y, kTile - 1);
    }
    void Rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color) {
        Paint(color, [=](int32_t sx, int32_t sy) {
            return sx >= x * 8 && sx < (x + w) * 8 && sy >= y * 8 && sy < (y + h) * 8;
        });
    }
    // Disc, or ring when `inner` is not 0
    void Ellipse(int32_t cx, int32_t cy, int32_t rx, int32_t ry, uint32_t color, int32_t inner = 0) {
        auto in = [](int32_t dx, int32_t dy, int32_t a, int32_t b) {
            return dx * dx * b * b + dy * dy * a * a <= 64 * a * a * b * b;
        };
        Paint(color, [=](int32_t sx, int32_t sy) {
            const int32_t dx = sx - cx * 8, dy = sy - cy * 8;
            return in(dx, dy, rx, ry) && !(inner && in(dx, dy, rx - inner, ry - inner));
        });
    }
    // Segment with round ends, `width` pixels thick
    void Line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t width, uint32_t color) {
        const int32_t vx = (x1 - x0) * 8, vy = (y1 - y0) * 8;
        const int32_t len2 = vx * vx + vy * vy, r2 = width * width * 16;
        Paint(color, [=](int32_t sx, int32_t sy) {
            const int32_t px = sx - x0 * 8, py = sy - y0 * 8;
            const int32_t along = px * vx + py * vy;
            if (along <= 0) return px * px + py * py <= r2;
            if (along >= len2) {
                const int32_t qx = px - vx, qy = py - vy;
                return qx * qx + qy * qy <= r2;
            }
            const int32_t across = px * vy - py * vx;   // distance * length
            return (int64_t)across * across <= (int64_t)r2 * len2;
        });
    }

private:
    static uint32_t Mix(uint32_t a, uint32_t b, int32_t t, int32_t max) {
        uint32_t out = 0xFF000000u;
        for (uint32_t shift = 0; shift < 24; shift += 8) {
            const uint32_t from = (a >> shift) & 255u, to = (b >> shift) & 255u;
            out |= ((from * (uint32_t)(max - t) + to * (uint32_t)t) / (uint32_t)max) << shift;
        }
        return out;
    }
    template <class Inside> void Paint(uint32_t color, Inside inside) {
        for (int32_t y = 0; y < kTile; ++y) {
            for (int32_t x = 0; x < kTile; ++x) {
                int32_t hits = 0;
                for (int32_t s = 0; s < 16; ++s)
                    if (inside(x * 8 + 1 + (s & 3) * 2, y * 8 + 1 + (s >> 2) * 2)) ++hits;
                uint32_t& p = px_[y * kTile + x];
                if (hits) p = Mix(p, color, hits, 16);
            }
        }
    }
    uint32_t* px_;
};

char Lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

Picture FindPicture(const char* icon) {
    if (icon) {
        for (const PictureName& p : kPictures) {
            uint32_t i = 0;
            while (p.name[i] && Lower(icon[i]) == p.name[i]) ++i;
            if (!p.name[i] && (!icon[i] || icon[i] == '.')) return p.picture;
        }
    }
    return Picture::Letter;
}

void Draw(Picture picture, char letter, uint32_t* pixels) {
    constexpr uint32_t kWhite = 0xFFF8FAFCu;
    Painter p(pixels);
    switch (picture) {
        case Picture::Terminal:
            p.Background(0xFF3A4557u, 0xFF111827u);
            p.Line(9, 11, 16, 18, 3, 0xFF4ADE80u);
            p.Line(16, 18, 9, 25, 3, 0xFF4ADE80u);
            p.Rect(19, 24, 9, 3, kWhite);
            break;
        case Picture::Files:
            p.Background(0xFF3B82F6u, 0xFF1D4ED8u);
            p.Rect(7, 9, 10, 5, 0xFFD99A1Cu);
            p.Rect(7, 12, 22, 15, 0xFFD99A1Cu);
            p.Rect(9, 14, 18, 4, kWhite);
            p.Rect(7, 16, 22, 11, 0xFFFACC4Du);
            break;
        case Picture::Ide:
            p.Background(0xFF8B5CF6u, 0xFF5B21B6u);
            p.Line(12, 12, 6, 18, 3, kWhite);
            p.Line(6, 18, 12, 24, 3, kWhite);
            p.Line(24, 12, 30, 18, 3, kWhite);
            p.Line(30, 18, 24, 24, 3, kWhite);
            p.Line(20, 10, 16, 26, 2, 0xFFFDE68Au);
            break;
        case Picture::Processes:
            p.Background(0xFF14B8A6u, 0xFF0F766Eu);
            p.Line(5, 19, 11, 19, 2, kWhite);
            p.Line(11, 19, 15, 9, 2, kWhite);
            p.Line(15, 9, 20, 27, 2, kWhite);
            p.Line(20, 27, 24, 19, 2, kWhite);
            p.Line(24, 19, 31, 19, 2, kWhite);
            break;
        case Picture::Top:
            p.Background(0xFFFB923Cu, 0xFFC2410Cu);
            p.Rect(8, 19, 4, 8, kWhite);
            p.Rect(14, 13, 4, 14, kWhite);
            p.Rect(20, 16, 4, 11, kWhite);
            p.Rect(26, 8, 4, 19, kWhite);
            break;
        case Picture::Hardware:
            p.Background(0xFF64748Bu, 0xFF334155u);
            for (int32_t i = 0; i < 4; ++i) {
                p.Rect(11 + i * 4, 6, 2, 24, 0xFFFCD34Du);
                p.Rect(6, 11 + i * 4, 24, 2, 0xFFFCD34Du);
            }
            p.Rect(9, 9, 18, 18, 0xFF0F172Au);
            p.Rect(13, 13, 10, 10, 0xFF38BDF8u);
            break;
        case Picture::Report:
            p.Background(0xFF64748Bu, 0xFF334155u);
            p.Rect(9, 6, 18, 24, kWhite);
            p.Rect(12, 10, 12, 2, 0xFF0EA5E9u);
            for (int32_t i = 0; i < 3; ++i) {
                p.Rect(12, 15 + i * 4, 2, 2, 0xFF22C55Eu);
                p.Rect(16, 15 + i * 4, 8, 2, 0xFF94A3B8u);
            }
            break;
        case Picture::Player:
            p.Background(0xFFF472B6u, 0xFFBE185Du);
            p.Ellipse(12, 25, 4, 3, kWhite);
            p.Ellipse(24, 23, 4, 3, kWhite);
            p.Line(15, 25, 15, 11, 2, kWhite);
            p.Line(27, 23, 27, 9, 2, kWhite);
            p.Line(15, 11, 27, 9, 4, kWhite);
            break;
        case Picture::Browser:
            p.Background(0xFF38BDF8u, 0xFF0369A1u);
            p.Ellipse(18, 18, 12, 12, kWhite, 2);
            p.Ellipse(18, 18, 6, 12, kWhite, 2);
            p.Rect(7, 17, 22, 2, kWhite);
            p.Line(10, 12, 26, 12, 1, kWhite);
            p.Line(10, 24, 26, 24, 1, kWhite);
            break;
        case Picture::Clock:
            p.Background(0xFFF87171u, 0xFFB91C1Cu);
            p.Ellipse(18, 18, 12, 12, kWhite);
            p.Line(18, 18, 18, 10, 2, 0xFF1E293Bu);
            p.Line(18, 18, 24, 21, 2, 0xFF1E293Bu);
            p.Ellipse(18, 18, 2, 2, 0xFFDC2626u);
            break;
        case Picture::Logs:
            // Lines of a log, each with its level's colour
            p.Background(0xFF334155u, 0xFF0F172Au);
            for (int32_t i = 0; i < 5; ++i) {
                const uint32_t level = i == 1 ? 0xFFF87171u : i == 3 ? 0xFFFACC15u : 0xFF38BDF8u;
                p.Rect(8, 8 + i * 5, 3, 3, level);
                p.Rect(13, 8 + i * 5, i & 1 ? 11 : 15, 3, 0xFFCBD5E1u);
            }
            break;
        case Picture::Letter: {
            p.Background(0xFF6B7A90u, 0xFF3F4A5Cu);
            if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 'a' + 'A');
            if (letter < 32 || letter > 126) letter = '?';
            const uint8_t* glyph = kos::gfx::kFont8x8Basic[letter - 32];
            for (int32_t y = 0; y < 24; ++y)
                for (int32_t x = 0; x < 24; ++x)
                    if (glyph[y / 3] & (1u << (x / 3))) pixels[(y + 6) * kTile + x + 6] = kWhite;
            break;
        }
    }
}

// Two lines, broken at a space if there is one; what does not fit ends in "..".
void SetLabel(Icon& icon, const char* name) {
    icon.lines[0][0] = icon.lines[1][0] = 0;
    uint32_t len = 0;
    while (name[len]) ++len;
    uint32_t cut = len, next = len;
    if (len > kLabelChars) {
        cut = next = kLabelChars;
        for (uint32_t i = kLabelChars; i > 0; --i)
            if (name[i] == ' ') { cut = i; next = i + 1; break; }
    }
    for (uint32_t i = 0; i < cut; ++i) icon.lines[0][i] = name[i];
    icon.lines[0][cut] = 0;
    uint32_t n = 0;
    for (; name[next + n] && n < kLabelChars; ++n) icon.lines[1][n] = name[next + n];
    icon.lines[1][n] = 0;
    if (name[next + n]) icon.lines[1][n - 1] = icon.lines[1][n - 2] = '.';
}

void DrawLabel(uint32_t cell_x, uint32_t y, const char* text) {
    uint32_t len = 0;
    while (text[len]) ++len;
    const uint32_t x = cell_x + (kCellW - len * 8u) / 2u;
    for (uint32_t i = 0; i < len; ++i) {
        char ch = text[i];
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[ch - 32];
        Compositor::DrawGlyph8x8(x + i * 8u + 1u, y + 1u, glyph, 0xFF05080Eu, 0);
        Compositor::DrawGlyph8x8(x + i * 8u, y, glyph, theme::kTextPrimary, 0);
    }
}

// Case-insensitive order of two names
bool Before(const char* a, const char* b) {
    for (uint32_t i = 0;; ++i) {
        const char x = Lower(a[i]), y = Lower(b[i]);
        if (x != y || !x) return x < y;
    }
}

bool SameText(const char* a, const char* b) {
    uint32_t i = 0;
    for (; a[i] && a[i] == b[i]; ++i) {}
    return a[i] == b[i];
}

void Copy(char* dst, uint32_t size, const char* src) {
    uint32_t i = 0;
    for (; src && src[i] && i + 1 < size; ++i) dst[i] = src[i];
    dst[i] = 0;
}

int32_t At(int32_t col, int32_t row, int32_t except) {
    for (uint32_t i = 0; i < g_count; ++i)
        if ((int32_t)i != except && g_icons[i].col == col && g_icons[i].row == row) return (int32_t)i;
    return -1;
}

void Place(Icon& icon) {
    icon.x = g_area.x + kMargin + (uint32_t)icon.col * kCellW;
    icon.y = g_area.y + (uint32_t)icon.row * kCellH;
}

// The cell nearest to a cell-sized box whose corner is at (x, y)
void Nearest(int32_t x, int32_t y, int32_t& col, int32_t& row) {
    col = (x - (int32_t)g_area.x - (int32_t)kMargin + (int32_t)kCellW / 2) / (int32_t)kCellW;
    row = (y - (int32_t)g_area.y + (int32_t)kCellH / 2) / (int32_t)kCellH;
    if (x - (int32_t)g_area.x - (int32_t)kMargin + (int32_t)kCellW / 2 < 0) col = 0;
    if (y - (int32_t)g_area.y + (int32_t)kCellH / 2 < 0) row = 0;
    if (col >= g_cols) col = g_cols - 1;
    if (row >= g_rows) row = g_rows - 1;
}

void UpdateWidth() {
    int32_t cols = 0;
    for (; cols < g_cols; ++cols) {
        bool used = false;
        for (uint32_t i = 0; i < g_count && !used; ++i) used = g_icons[i].col == cols;
        if (!used) break;
    }
    g_width = cols ? kMargin + (uint32_t)cols * kCellW : 0u;
}

}  // namespace

void Clear() {
    g_count = g_width = 0;
    g_hover = g_selected = g_last_click = g_drag = -1;
    g_dragging = false;
}

void Add(const char* name, const char* icon, const char* category) {
    if (!name || g_count >= kMaxIcons) return;
    Icon& item = g_icons[g_count++];
    item.x = item.y = 0;
    item.col = item.row = -1;
    Copy(item.name, sizeof item.name, name);
    Copy(item.category, sizeof item.category, category);
    SetLabel(item, name);
    Draw(FindPicture(icon), name[0], item.pixels);
}

void PlaceAt(uint32_t index, int32_t col, int32_t row) {
    if (index >= g_count) return;
    g_icons[index].col = col;
    g_icons[index].row = row;
}

void Layout(const kos::gfx::Rect& area) {
    g_area = area;
    g_rows = area.h > kMargin ? (int32_t)((area.h - kMargin) / kCellH) : 0;
    g_cols = area.w > kMargin ? (int32_t)((area.w - kMargin) / kCellW) : 0;
    if (g_rows < 1) g_rows = 1;
    if (g_cols < 1) g_cols = 1;
    // Cells outside the area, or taken by an earlier icon, are given up
    for (uint32_t i = 0; i < g_count; ++i) {
        Icon& icon = g_icons[i];
        if (icon.col < 0 || icon.row < 0 || icon.col >= g_cols || icon.row >= g_rows) icon.col = icon.row = -1;
        else {
            const int32_t other = At(icon.col, icon.row, (int32_t)i);
            if (other >= 0 && other < (int32_t)i) icon.col = icon.row = -1;
        }
    }
    // The rest take the free cells, column by column. More icons than cells
    // share the last one.
    int32_t next = 0;
    for (uint32_t i = 0; i < g_count; ++i) {
        Icon& icon = g_icons[i];
        if (icon.col < 0) {
            while (next < g_cols * g_rows && At(next / g_rows, next % g_rows, (int32_t)i) >= 0) ++next;
            const int32_t cell = next < g_cols * g_rows ? next : g_cols * g_rows - 1;
            icon.col = cell / g_rows;
            icon.row = cell % g_rows;
        }
        Place(icon);
    }
    UpdateWidth();
    RequestRedraw();
}

uint32_t Width() { return g_width; }

void Sort(SortKey key) {
    uint32_t order[kMaxIcons];
    for (uint32_t i = 0; i < g_count; ++i) order[i] = i;
    for (uint32_t i = 1; i < g_count; ++i) {
        const uint32_t k = order[i];
        uint32_t j = i;
        for (; j > 0; --j) {
            const Icon& a = g_icons[k];
            const Icon& b = g_icons[order[j - 1]];
            bool before = Before(a.name, b.name);
            if (key == SortKey::Type && !SameText(a.category, b.category)) {
                // Icons without a category go last
                before = a.category[0] && (!b.category[0] || Before(a.category, b.category));
            }
            if (!before) break;
            order[j] = order[j - 1];
        }
        order[j] = k;
    }
    for (uint32_t i = 0; i < g_count; ++i) {
        g_icons[order[i]].col = (int32_t)i / g_rows;
        g_icons[order[i]].row = (int32_t)i % g_rows;
    }
    Layout(g_area);
}

uint32_t Format(char* out, uint32_t size) {
    uint32_t n = 0;
    auto put = [&](char c) { if (n + 1 < size) out[n++] = c; };
    auto num = [&](uint32_t v) {
        char digits[10];
        uint32_t k = 0;
        do { digits[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) put(digits[--k]);
    };
    for (uint32_t i = 0; i < g_count; ++i) {
        num((uint32_t)g_icons[i].col); put(' ');
        num((uint32_t)g_icons[i].row); put(' ');
        for (const char* c = g_icons[i].name; *c; ++c) put(*c);
        put('\n');
    }
    if (size) out[n] = 0;
    return n;
}

void Apply(const char* text, uint32_t len) {
    uint32_t at = 0;
    while (at < len) {
        uint32_t end = at;
        while (end < len && text[end] != '\n' && text[end] != '\r') ++end;
        int32_t v[2] = {-1, -1};
        uint32_t p = at;
        for (int32_t k = 0; k < 2; ++k) {
            if (p >= end || text[p] < '0' || text[p] > '9') break;
            v[k] = 0;
            while (p < end && text[p] >= '0' && text[p] <= '9' && v[k] < 1000) v[k] = v[k] * 10 + (text[p++] - '0');
            if (p < end && text[p] == ' ') ++p;
        }
        char name[kNameMax];
        uint32_t k = 0;
        while (p < end && k + 1 < sizeof name) name[k++] = text[p++];
        name[k] = 0;
        if (v[1] >= 0)
            for (uint32_t i = 0; i < g_count; ++i)
                if (SameText(g_icons[i].name, name)) PlaceAt(i, v[0], v[1]);
        at = end + 1;
    }
}

namespace {

// An icon whose cell has its top left corner at (cx, cy)
void DrawIcon(const Icon& icon, uint32_t cx, uint32_t cy, bool selected, bool hover) {
        if (selected || hover) {
            Compositor::FillRect(cx, cy, kCellW - 2u, kCellH - 2u,
                                 selected ? theme::kAccent : theme::kBorderStrong);
            Compositor::FillRect(cx + 1u, cy + 1u, kCellW - 4u, kCellH - 4u,
                                 selected ? theme::kTaskBtnFocused : theme::kSurfaceHover);
        }
        const uint32_t x = cx + (kCellW - kTile) / 2u, y = cy + 3u;
        for (int32_t row = 0; row < kCornerRows; ++row) {
            const uint32_t cut = kCorner[row], bottom = kTile - 1 - row;
            Compositor::DrawImage(x + cut, y + row, kTile - 2u * cut, 1,
                                  icon.pixels + row * kTile + cut, kTile);
            Compositor::DrawImage(x + cut, y + bottom, kTile - 2u * cut, 1,
                                  icon.pixels + bottom * kTile + cut, kTile);
        }
        Compositor::DrawImage(x, y + kCornerRows, kTile, kTile - 2 * kCornerRows,
                              icon.pixels + kCornerRows * kTile, kTile);
        DrawLabel(cx, cy + 41u, icon.lines[0]);
        DrawLabel(cx, cy + 50u, icon.lines[1]);
}

void Outline(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    Compositor::FillRect(x, y, w, 1, color);
    Compositor::FillRect(x, y + h - 1u, w, 1, color);
    Compositor::FillRect(x, y, 1, h, color);
    Compositor::FillRect(x + w - 1u, y, 1, h, color);
}

}  // namespace

void Render() {
    for (uint32_t i = 0; i < g_count; ++i) {
        if (g_dragging && (int32_t)i == g_drag) continue;
        const Icon& icon = g_icons[i];
        DrawIcon(icon, icon.x, icon.y, (int32_t)i == g_selected, (int32_t)i == g_hover);
    }
    if (g_dragging && g_drag >= 0) {
        // Where it will land, then the icon under the pointer
        int32_t col, row;
        const int32_t x = (int32_t)g_icons[g_drag].x + g_drag_x - g_press_x;
        const int32_t y = (int32_t)g_icons[g_drag].y + g_drag_y - g_press_y;
        Nearest(x, y, col, row);
        Outline(g_area.x + kMargin + (uint32_t)col * kCellW, g_area.y + (uint32_t)row * kCellH,
                kCellW - 2u, kCellH - 2u, theme::kAccent);
        DrawIcon(g_icons[g_drag], (uint32_t)(x < 0 ? 0 : x), (uint32_t)(y < 0 ? 0 : y), true, false);
    }
}

bool DrawSmall(const char* name, uint32_t x, uint32_t y, uint32_t size) {
    if (!name || size < 8u || size > (uint32_t)kTile) return false;
    const Icon* icon = nullptr;
    for (uint32_t i = 0; i < g_count && !icon; ++i)
        if (SameText(g_icons[i].name, name)) icon = &g_icons[i];
    if (!icon) return false;
    // Each pixel of the small square averages the part of the tile it covers:
    // in units of 1/size of a tile pixel, it spans [d * kTile, (d + 1) * kTile)
    static uint32_t small[kTile * kTile];
    const uint32_t S = (uint32_t)kTile;
    for (uint32_t dy = 0; dy < size; ++dy) {
        for (uint32_t dx = 0; dx < size; ++dx) {
            uint32_t sum[3] = {0, 0, 0}, total = 0;
            const uint32_t x0 = dx * S, x1 = x0 + S, y0 = dy * S, y1 = y0 + S;
            for (uint32_t sy = y0 / size; sy * size < y1; ++sy) {
                const uint32_t top = sy * size > y0 ? sy * size : y0;
                const uint32_t bottom = (sy + 1) * size < y1 ? (sy + 1) * size : y1;
                for (uint32_t sx = x0 / size; sx * size < x1; ++sx) {
                    const uint32_t left = sx * size > x0 ? sx * size : x0;
                    const uint32_t right = (sx + 1) * size < x1 ? (sx + 1) * size : x1;
                    const uint32_t w = (right - left) * (bottom - top);
                    const uint32_t p = icon->pixels[sy * S + sx];
                    sum[0] += (p & 255u) * w;
                    sum[1] += (p >> 8 & 255u) * w;
                    sum[2] += (p >> 16 & 255u) * w;
                    total += w;
                }
            }
            small[dy * size + dx] = 0xFF000000u | (sum[2] / total) << 16 | (sum[1] / total) << 8 | sum[0] / total;
        }
    }
    // The tile's rounded corners, scaled
    for (uint32_t row = 0; row < size; ++row) {
        const uint32_t from_edge = row < size - 1u - row ? row : size - 1u - row;
        const uint32_t src_row = from_edge * S / size;
        const uint32_t cut = src_row < (uint32_t)kCornerRows ? (kCorner[src_row] * size + S / 2u) / S : 0u;
        if (2u * cut >= size) continue;
        Compositor::DrawImage(x + cut, y + row, size - 2u * cut, 1, small + row * size + cut, size);
    }
    return true;
}

bool Has(const char* name) {
    for (uint32_t i = 0; name && i < g_count; ++i)
        if (SameText(g_icons[i].name, name)) return true;
    return false;
}

int32_t HitTest(int32_t x, int32_t y) {
    for (uint32_t i = 0; i < g_count; ++i) {
        const int32_t dx = x - (int32_t)g_icons[i].x, dy = y - (int32_t)g_icons[i].y;
        if (dx >= 0 && dy >= 0 && dx < (int32_t)kCellW - 2 && dy < (int32_t)kCellH - 2) return (int32_t)i;
    }
    return -1;
}

void Hover(int32_t index) {
    if (index == g_hover) return;
    g_hover = index;
    RequestRedraw();
}

bool Press(int32_t index, uint32_t now_ms) {
    const bool doubled = index >= 0 && index == g_last_click && now_ms - g_last_click_ms <= kDoubleClickMs;
    g_last_click = doubled ? -1 : index;
    g_last_click_ms = now_ms;
    if (g_selected != index) {
        g_selected = index;
        RequestRedraw();
    }
    return doubled;
}

void BeginDrag(int32_t index, int32_t x, int32_t y) {
    g_drag = index;
    g_dragging = false;
    g_press_x = g_drag_x = x;
    g_press_y = g_drag_y = y;
}

bool DragMove(int32_t x, int32_t y) {
    if (g_drag < 0) return false;
    if (!g_dragging) {
        const int32_t dx = x - g_press_x, dy = y - g_press_y;
        if (dx * dx + dy * dy < kDragStart * kDragStart) return false;
        g_dragging = true;
        g_hover = -1;
        g_last_click = -1;              // a drag is never the first half of a double click
    }
    if (x != g_drag_x || y != g_drag_y) {
        g_drag_x = x;
        g_drag_y = y;
        RequestRedraw();
    }
    return true;
}

bool EndDrag(int32_t x, int32_t y) {
    const int32_t index = g_drag;
    const bool dragging = g_dragging;
    g_drag = -1;
    g_dragging = false;
    if (index < 0 || !dragging) return false;
    Icon& icon = g_icons[index];
    int32_t col, row;
    Nearest((int32_t)icon.x + x - g_press_x, (int32_t)icon.y + y - g_press_y, col, row);
    RequestRedraw();
    if (col == icon.col && row == icon.row) return false;
    const int32_t other = At(col, row, index);
    if (other >= 0) {                     // they trade places
        g_icons[other].col = icon.col;
        g_icons[other].row = icon.row;
        Place(g_icons[other]);
    }
    icon.col = col;
    icon.row = row;
    Place(icon);
    UpdateWidth();
    return true;
}

bool DragPending() { return g_drag >= 0; }
bool Dragging() { return g_dragging; }

}}}
