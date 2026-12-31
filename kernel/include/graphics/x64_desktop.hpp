#pragma once
// The first x86-64 desktop (#388): drawn on the firmware's linear
// framebuffer (UEFI GOP), 32 bits per pixel, 0x00RRGGBB.
//
// - A background, a top bar, one window (a small terminal: lines of text
//   and an input line) and a mouse pointer drawn with save-under, so moving
//   it never redraws anything else.
// - Keys edit the input line; Enter hands the line to the kernel
//   (kernel/arch/x86_64/desktop64.cpp), which answers with lines.
// - A click inside the window makes its title bar active, outside it
//   inactive: what the click did is visible on the screen.
//
// Pure: the kernel and the host tests (kernel/tests/drivers/test_x64_drivers.cpp)
// draw with the same code into a pixel buffer.
#include <common/types.hpp>

namespace kos { namespace gfx {
extern const kos::common::uint8_t kFont8x8Basic[96][8];
}}

namespace kos::x64gfx {
using kos::common::int32_t;
using kos::common::uint8_t;
using kos::common::uint32_t;

namespace color {
constexpr uint32_t kBackTop = 0x00203A5C, kBackBottom = 0x000E1622;
constexpr uint32_t kBar = 0x00151C26, kBarText = 0x00E6EDF5;
constexpr uint32_t kTitleActive = 0x003A6EA5, kTitleInactive = 0x00505A66, kTitleText = 0x00FFFFFF;
constexpr uint32_t kBody = 0x00101418, kText = 0x00C8D3DE, kInput = 0x0080E080, kBorder = 0x00000000;
constexpr uint32_t kPointer = 0x00FFFFFF, kPointerEdge = 0x00000000;
}

struct Rect {
    int32_t x = 0, y = 0, w = 0, h = 0;
    bool Contains(int32_t px, int32_t py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

struct Canvas {
    uint32_t* px = nullptr;
    uint32_t stride = 0;        // pixels per row
    int32_t w = 0, h = 0;

    void Put(int32_t x, int32_t y, uint32_t c) {
        if (x >= 0 && y >= 0 && x < w && y < h) px[uint32_t(y) * stride + uint32_t(x)] = c;
    }
    uint32_t Get(int32_t x, int32_t y) const {
        return (x >= 0 && y >= 0 && x < w && y < h) ? px[uint32_t(y) * stride + uint32_t(x)] : 0;
    }
    void Fill(Rect r, uint32_t c) {
        const int32_t x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y;
        const int32_t x1 = r.x + r.w > w ? w : r.x + r.w, y1 = r.y + r.h > h ? h : r.y + r.h;
        for (int32_t y = y0; y < y1; ++y)
            for (int32_t x = x0; x < x1; ++x) px[uint32_t(y) * stride + uint32_t(x)] = c;
    }
    // 8x8 glyphs (LSB = left pixel) scaled by `s`; returns the end x
    int32_t Text(int32_t x, int32_t y, const char* t, uint32_t c, int32_t s = 1, int32_t max_chars = 1 << 20) {
        for (int32_t n = 0; *t && n < max_chars; ++t, ++n, x += 8 * s) {
            const unsigned char ch = static_cast<unsigned char>(*t);
            if (ch < 32 || ch > 127) continue;
            const uint8_t* g = kos::gfx::kFont8x8Basic[ch - 32];
            for (int32_t row = 0; row < 8; ++row)
                for (int32_t col = 0; col < 8; ++col)
                    if ((g[row] >> col) & 1)
                        for (int32_t dy = 0; dy < s; ++dy)
                            for (int32_t dx = 0; dx < s; ++dx) Put(x + col * s + dx, y + row * s + dy, c);
        }
        return x;
    }
};

// The pointer: an arrow, 1 = edge, 2 = fill
constexpr int32_t kPointerW = 12, kPointerH = 19;
inline uint8_t PointerPixel(int32_t x, int32_t y) {
    static const char* const rows[kPointerH] = {
        "1...........", "11..........", "121.........", "1221........", "12221.......",
        "122221......", "1222221.....", "12222221....", "122222221...", "1222222221..",
        "12222222221.", "122222211111", "1222121.....", "1221.121....", "121..121....",
        "11....121...", "1.....121...", ".......121..", "........11..",
    };
    const char c = rows[y][x];
    return c == '1' ? 1 : c == '2' ? 2 : 0;
}

class Desktop {
public:
    static constexpr int32_t kScale = 2, kChar = 8 * kScale, kLineH = kChar + 4;
    static constexpr int32_t kBarH = 28, kTitleH = 26;
    static constexpr uint32_t kLines = 24, kCols = 72;

    void Init(int32_t w, int32_t h, const char* title) {
        w_ = w;
        h_ = h;
        title_ = title;
        int32_t ww = w * 3 / 4, wh = h * 3 / 5;
        if (ww > int32_t(kCols) * kChar + 24) ww = int32_t(kCols) * kChar + 24;
        win_ = Rect{(w - ww) / 2, kBarH + (h - kBarH - wh) / 3, ww, wh};
        body_ = Rect{win_.x + 2, win_.y + kTitleH, win_.w - 4, win_.h - kTitleH - 2};
        cols_ = uint32_t((body_.w - 16) / kChar);
        if (cols_ > kCols - 1) cols_ = kCols - 1;
        rows_ = uint32_t((body_.h - 16) / kLineH) - 1;   // the last row is the input line
        if (rows_ > kLines) rows_ = kLines;
        px_ = w / 2;
        py_ = h / 2;
    }

    // ---- what the kernel says and what the user types

    void AddLine(const char* t) {
        if (count_ == kLines) {
            for (uint32_t i = 1; i < kLines; ++i) Copy(lines_[i - 1], lines_[i]);
            --count_;
        }
        uint32_t n = 0;
        for (; t[n] && n < kCols - 1; ++n) lines_[count_][n] = t[n];
        lines_[count_][n] = 0;
        ++count_;
    }
    void Clear() { count_ = 0; }
    // A character from the keyboard: true when Enter completed a line,
    // copied to `line` (kCols bytes) and the input emptied
    bool Key(char c, char* line) {
        if (c == '\n') {
            Copy(line, input_);
            input_n_ = 0;
            input_[0] = 0;
            return true;
        }
        if (c == '\b') {
            if (input_n_) input_[--input_n_] = 0;
            return false;
        }
        if (c >= 32 && c < 127 && input_n_ + 3 < cols_) {
            input_[input_n_++] = c;
            input_[input_n_] = 0;
        }
        return false;
    }
    const char* Input() const { return input_; }

    // ---- drawing

    void DrawAll(Canvas& c) {
        for (int32_t y = 0; y < h_; ++y) {
            const uint32_t t = uint32_t(y) * 255u / uint32_t(h_ > 1 ? h_ - 1 : 1);
            c.Fill(Rect{0, y, w_, 1}, Mix(color::kBackTop, color::kBackBottom, t));
        }
        c.Fill(Rect{0, 0, w_, kBarH}, color::kBar);
        c.Text(10, (kBarH - 16) / 2, "KOs", color::kBarText, 2);
        c.Text(10 + 4 * kChar, (kBarH - 8) / 2, bar_right_ ? bar_right_ : "x86-64", color::kBarText, 1);
        DrawWindow(c);
        Show(c);
    }
    void DrawWindow(Canvas& c) {
        c.Fill(Rect{win_.x - 1, win_.y - 1, win_.w + 2, win_.h + 2}, color::kBorder);
        DrawTitle(c);
        DrawBody(c);
    }
    void DrawTitle(Canvas& c) {
        c.Fill(Rect{win_.x, win_.y, win_.w, kTitleH}, active_ ? color::kTitleActive : color::kTitleInactive);
        c.Text(win_.x + 10, win_.y + (kTitleH - 16) / 2, title_, color::kTitleText, 2);
    }
    void DrawBody(Canvas& c) {
        c.Fill(Rect{win_.x, win_.y + kTitleH, win_.w, win_.h - kTitleH}, color::kBody);
        const uint32_t first = count_ > rows_ ? count_ - rows_ : 0;
        int32_t y = body_.y + 8;
        for (uint32_t i = first; i < count_; ++i, y += kLineH)
            c.Text(body_.x + 8, y, lines_[i], color::kText, kScale, int32_t(cols_));
        const Rect in = InputRow();
        int32_t x = c.Text(in.x, in.y, "> ", color::kInput, kScale);
        x = c.Text(x, in.y, input_, color::kInput, kScale, int32_t(cols_) - 3);
        c.Fill(Rect{x, in.y + kChar - 3, kChar - 2, 3}, color::kInput);   // the caret
    }
    void SetBarRight(const char* t) { bar_right_ = t; }

    // Redraw what a key changed, the pointer kept above it
    void Refresh(Canvas& c) {
        Hide(c);
        DrawBody(c);
        Show(c);
    }

    // ---- the pointer

    void Show(Canvas& c) {
        for (int32_t y = 0; y < kPointerH; ++y)
            for (int32_t x = 0; x < kPointerW; ++x) {
                under_[y * kPointerW + x] = c.Get(px_ + x, py_ + y);
                const uint8_t p = PointerPixel(x, y);
                if (p) c.Put(px_ + x, py_ + y, p == 1 ? color::kPointerEdge : color::kPointer);
            }
        shown_ = true;
    }
    void Hide(Canvas& c) {
        if (!shown_) return;
        for (int32_t y = 0; y < kPointerH; ++y)
            for (int32_t x = 0; x < kPointerW; ++x)
                if (PointerPixel(x, y)) c.Put(px_ + x, py_ + y, under_[y * kPointerW + x]);
        shown_ = false;
    }
    void MoveBy(Canvas& c, int32_t dx, int32_t dy) {
        Hide(c);
        px_ = Clamp(px_ + dx, 0, w_ - 1);
        py_ = Clamp(py_ + dy, 0, h_ - 1);
        Show(c);
    }
    // A left click at the pointer: true when the window's focus changed
    bool Click(Canvas& c) {
        const bool inside = win_.Contains(px_, py_);
        if (inside == active_) return false;
        active_ = inside;
        Hide(c);
        DrawTitle(c);
        Show(c);
        return true;
    }

    int32_t X() const { return px_; }
    int32_t Y() const { return py_; }
    bool Active() const { return active_; }
    Rect Window() const { return win_; }
    Rect Body() const { return body_; }
    Rect InputRow() const { return Rect{body_.x + 8, body_.y + 8 + int32_t(rows_) * kLineH, body_.w - 16, kChar}; }
    uint32_t Rows() const { return rows_; }
    uint32_t Cols() const { return cols_; }

private:
    static int32_t Clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }
    static void Copy(char* d, const char* s) {
        uint32_t i = 0;
        for (; s[i] && i < kCols - 1; ++i) d[i] = s[i];
        d[i] = 0;
    }
    static uint32_t Mix(uint32_t a, uint32_t b, uint32_t t) {
        uint32_t out = 0;
        for (int sh = 0; sh <= 16; sh += 8) {
            const uint32_t x = (a >> sh) & 0xFF, y = (b >> sh) & 0xFF;
            out |= ((x * (255 - t) + y * t) / 255) << sh;
        }
        return out;
    }

    int32_t w_ = 0, h_ = 0;
    const char* title_ = "";
    const char* bar_right_ = nullptr;
    Rect win_, body_;
    uint32_t cols_ = 0, rows_ = 0;
    char lines_[kLines][kCols] = {};
    uint32_t count_ = 0;
    char input_[kCols] = {};
    uint32_t input_n_ = 0;
    int32_t px_ = 0, py_ = 0;
    bool shown_ = false, active_ = true;
    uint32_t under_[kPointerW * kPointerH] = {};
};

}  // namespace kos::x64gfx
