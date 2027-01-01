#pragma once
// The x86-64 desktop (#388, #389): drawn on the firmware's linear
// framebuffer, 32 bits per pixel, 0x00RRGGBB.
//
// - A background and a top bar.
// - The terminal window: a grid of characters with a cursor, the console
//   of Ring 3 programs. Keys typed while it has the focus are edited here
//   as a line (echo, Backspace, Ctrl+C drops it) and handed over with Enter
//   (TakeLine).
// - Application windows (the gfx API of kos/gfx.h): a client area the
//   program fills with present(), a title bar with a close box, events
//   (keys, mouse, focus, close) queued per window for next_event().
// - Stacking: a click raises a window and gives it the focus; the top one
//   gets the keys. A click on the background takes the focus away (no
//   window gets keys, every title inactive) until a window is clicked. A window that changes while covered is redrawn with the
//   ones above it, so the screen is always the stack painted bottom up.
// - A mouse pointer drawn with save-under: moving it restores exactly the
//   pixels it covered.
//
// Pure: the kernel (kernel/arch/x86_64/drivers64.cpp) and the host tests
// (kernel/tests/drivers/test_x64_drivers.cpp) draw with the same code into
// a pixel buffer. The kernel calls it under its lock.
#include <common/types.hpp>

namespace kos { namespace gfx {
extern const kos::common::uint8_t kFont8x8Basic[96][8];
}}

namespace kos::x64gfx {
using kos::common::int32_t;
using kos::common::uint8_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

namespace color {
constexpr uint32_t kBackTop = 0x00203A5C, kBackBottom = 0x000E1622;
constexpr uint32_t kBar = 0x00151C26, kBarText = 0x00E6EDF5;
constexpr uint32_t kTitleActive = 0x003A6EA5, kTitleInactive = 0x00505A66, kTitleText = 0x00FFFFFF;
constexpr uint32_t kBody = 0x00101418, kText = 0x00C8D3DE, kInput = 0x0080E080, kBorder = 0x00000000;
constexpr uint32_t kClose = 0x00C04040;
constexpr uint32_t kPointer = 0x00FFFFFF, kPointerEdge = 0x00000000;
}

struct Rect {
    int32_t x = 0, y = 0, w = 0, h = 0;
    bool Contains(int32_t px, int32_t py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    bool Overlaps(const Rect& o) const { return x < o.x + o.w && o.x < x + w && y < o.y + o.h && o.y < y + h; }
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
        for (int32_t n = 0; *t && n < max_chars; ++t, ++n, x += 8 * s) Glyph(x, y, *t, c, s);
        return x;
    }
    void Glyph(int32_t x, int32_t y, char ch, uint32_t c, int32_t s) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u < 32 || u > 127) return;
        const uint8_t* g = kos::gfx::kFont8x8Basic[u - 32];
        for (int32_t row = 0; row < 8; ++row)
            for (int32_t col = 0; col < 8; ++col)
                if ((g[row] >> col) & 1)
                    for (int32_t dy = 0; dy < s; ++dy)
                        for (int32_t dx = 0; dx < s; ++dx) Put(x + col * s + dx, y + row * s + dy, c);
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

// An event of an application window: the layout of kos_gfx_event_t
// (kos/gfx.h); the kernel checks they agree
struct Event {
    uint32_t type, window, key, text, modifiers, flags, count, time_ms;
};
namespace ev {
constexpr uint32_t kKeyDown = 1, kKeyUp = 2, kFocusIn = 3, kFocusOut = 4, kClose = 5, kOverflow = 6;
constexpr uint32_t kMouseDown = 7, kMouseUp = 8, kMouseMove = 9;
}
namespace err {   // the KOS_GFX_E_* codes
constexpr int32_t kInvalid = -1, kUnavailable = -2, kNoMemory = -3, kLimit = -4, kHandle = -5;
}

class Desktop {
public:
    static constexpr int32_t kScale = 2, kChar = 8 * kScale, kLineH = kChar + 4;
    static constexpr int32_t kBarH = 28, kTitleH = 26, kCloseBox = 18;
    static constexpr uint32_t kMaxRows = 40, kMaxCols = 100, kLineMax = 200, kLines = 4;
    static constexpr uint32_t kApps = 4, kQueue = 64, kMaxW = 1024, kMaxH = 720;

    struct App {
        bool open = false;
        uint32_t owner = 0, handle = 0, w = 0, h = 0;
        uint32_t* pixels = nullptr;
        Rect frame;
        char title[48] = {};
        Event q[kQueue] = {};
        uint32_t qh = 0, qn = 0, dropped = 0;
    };

    void Init(int32_t w, int32_t h, const char* title) {
        w_ = w;
        h_ = h;
        title_ = title;
        int32_t ww = w * 3 / 4, wh = h * 3 / 5;
        if (ww > int32_t(kMaxCols) * kChar + 24) ww = int32_t(kMaxCols) * kChar + 24;
        term_ = Rect{(w - ww) / 2, kBarH + (h - kBarH - wh) / 3, ww, wh};
        cols_ = uint32_t((ww - 4 - 16) / kChar);
        rows_ = uint32_t((wh - kTitleH - 2 - 16) / kLineH);
        if (cols_ > kMaxCols) cols_ = kMaxCols;
        if (rows_ > kMaxRows) rows_ = kMaxRows;
        for (auto& row : cells_)
            for (auto& c : row) c = ' ';
        cx_ = cy_ = 0;
        order_n_ = 1;
        order_[0] = 0;            // 0: the terminal; 1..kApps: application slots
        px_ = w / 2;
        py_ = h / 2;
        next_handle_ = 1;
    }
    void SetBarRight(const char* t) { bar_right_ = t; }

    // ---- the terminal

    // Program output: printable ASCII, \n, \r, \t, \b (others shown as '?')
    void Write(Canvas& c, const char* t, uint32_t n) {
        const uint32_t row0 = cy_;
        bool scrolled = false;
        for (uint32_t i = 0; i < n; ++i) scrolled |= Put(t[i]);
        Hide(c);
        if (scrolled) PaintTerminal(c);
        else PaintRows(c, row0 < cy_ ? row0 : cy_, cy_);
        Show(c);
    }
    // A character typed while the terminal has the focus: echoed, edited
    // into the line; Enter queues it (true)
    bool Type(Canvas& c, char ch) {
        bool ready = false;
        char echo[1] = {0};
        if (ch == '\n') {
            if (lines_n_ < kLines) {
                char* dst = lines_[(lines_h_ + lines_n_) % kLines];
                for (uint32_t i = 0; i < line_n_; ++i) dst[i] = line_[i];
                dst[line_n_] = 0;
                ++lines_n_;
                ready = true;
            }
            line_n_ = 0;
            echo[0] = '\n';
        } else if (ch == '\b') {
            if (!line_n_) return false;
            --line_n_;
            echo[0] = '\b';
        } else if (ch == 3) {            // Ctrl+C: the line is dropped
            line_n_ = 0;
            Write(c, "^C\n", 3);
            return false;
        } else if (ch >= 32 && ch < 127) {
            if (line_n_ + 1 >= kLineMax) return false;
            line_[line_n_++] = ch;
            echo[0] = ch;
        } else {
            return false;
        }
        Write(c, echo, 1);
        return ready;
    }
    // The oldest line typed (without its \n), -1 when none is waiting
    int32_t TakeLine(char* out, uint32_t cap) {
        if (!lines_n_ || !cap) return -1;
        const char* src = lines_[lines_h_];
        uint32_t n = 0;
        while (src[n] && n + 1 < cap) { out[n] = src[n]; ++n; }
        out[n] = 0;
        lines_h_ = (lines_h_ + 1) % kLines;
        --lines_n_;
        return int32_t(n);
    }
    // Row r of the grid as text (cols_ characters) into out[kMaxCols + 1]
    void RowText(uint32_t r, char* out) const {
        uint32_t i = 0;
        for (; r < rows_ && i < cols_; ++i) out[i] = cells_[r][i];
        out[i] = 0;
    }
    uint32_t CursorX() const { return cx_; }
    uint32_t CursorY() const { return cy_; }

    // ---- application windows

    // A window of w x h for `owner`, its pixels in `buffer` (w * h words,
    // given by the caller, made black): its handle, or err::*
    int32_t Open(Canvas& c, uint32_t owner, uint32_t w, uint32_t h, const char* title, uint32_t* buffer, uint32_t now) {
        if (!w || !h || w > kMaxW || h > kMaxH || !buffer || !owner) return err::kInvalid;
        int slot = -1;
        for (uint32_t i = 0; i < kApps; ++i)
            if (!app_[i].open && slot < 0) slot = int(i);
        if (slot < 0) return err::kLimit;
        App& a = app_[slot];
        a = App{};
        a.open = true;
        a.owner = owner;
        a.handle = next_handle_++;
        if (!next_handle_) next_handle_ = 1;
        a.w = w;
        a.h = h;
        a.pixels = buffer;
        for (uint32_t i = 0; i < w * h; ++i) buffer[i] = 0;
        uint32_t n = 0;
        for (; title && title[n] && n + 1 < sizeof a.title; ++n) a.title[n] = title[n];
        a.title[n] = 0;
        const int32_t fw = int32_t(w) + 4, fh = int32_t(h) + kTitleH + 2;
        int32_t x = 120 + 36 * slot, y = kBarH + 40 + 36 * slot;
        if (x + fw > w_) x = w_ - fw > 0 ? w_ - fw : 0;
        if (y + fh > h_) y = h_ - fh > kBarH ? h_ - fh : kBarH;
        a.frame = Rect{x, y, fw, fh};
        Raise(c, slot + 1, now);
        return int32_t(a.handle);
    }
    // A window of owner (to copy pixels into), null when it is not one
    App* Find(uint32_t owner, uint32_t handle) {
        for (App& a : app_)
            if (a.open && a.owner == owner && a.handle == handle && handle) return &a;
        return nullptr;
    }
    // Its pixels changed (the caller copied them into its buffer)
    int32_t Presented(Canvas& c, uint32_t owner, uint32_t handle) {
        App* a = Find(owner, handle);
        if (!a) return err::kHandle;
        Hide(c);
        Repaint(c, int(a - app_) + 1);
        Show(c);
        return 0;
    }
    // The oldest event of `handle` (0: any window of owner): 1, or 0 when none
    int32_t NextEvent(uint32_t owner, uint32_t handle, Event& out) {
        if (handle && !Find(owner, handle)) return err::kHandle;
        for (uint32_t i = 0; i < kApps; ++i) {
            App& a = app_[i];
            if (!a.open || a.owner != owner || (handle && a.handle != handle) || !a.qn) continue;
            out = a.q[a.qh];
            a.qh = (a.qh + 1) % kQueue;
            --a.qn;
            return 1;
        }
        return 0;
    }
    // Its buffer back to the caller (to free), null when not a window of owner
    uint32_t* Close(Canvas& c, uint32_t owner, uint32_t handle) {
        App* a = Find(owner, handle);
        if (!a) return nullptr;
        uint32_t* buf = a->pixels;
        const int id = int(a - app_) + 1;
        const bool was_top = Top() == id;
        a->open = false;
        a->pixels = nullptr;
        RemoveFromOrder(id);
        if (capture_ == id) capture_ = 0;
        Hide(c);
        Background(c);
        Show(c);
        if (was_top && focus_) Focus(Top(), true, 0);
        return buf;
    }
    // Every window of an owner that ended: their buffers, to free (count)
    uint32_t CloseAll(Canvas& c, uint32_t owner, uint32_t** bufs, uint32_t cap) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < kApps; ++i)
            if (app_[i].open && app_[i].owner == owner) {
                uint32_t* b = Close(c, owner, app_[i].handle);
                if (b && n < cap) bufs[n++] = b;
            }
        return n;
    }
    uint32_t OpenWindows() const {
        uint32_t n = 0;
        for (const App& a : app_) n += a.open;
        return n;
    }

    // ---- input

    // A key: to the terminal's line, or as events to the top application
    // window. True when the terminal got a whole line.
    bool Key(Canvas& c, uint32_t key, char ch, bool pressed, uint32_t mods, uint32_t now) {
        if (!focus_) return false;
        const int top = Top();
        if (top <= 0) return pressed && ch ? Type(c, ch) : false;
        App& a = app_[top - 1];
        if (!key) return false;
        const uint32_t text = !pressed ? 0u : ch == '\n' ? 13u : uint32_t(uint8_t(ch));
        Push(a, Event{pressed ? ev::kKeyDown : ev::kKeyUp, a.handle, key, text, mods, 0, 0, now});
        return false;
    }
    void MoveBy(Canvas& c, int32_t dx, int32_t dy, uint32_t now) {
        Hide(c);
        px_ = Clamp(px_ + dx, 0, w_ - 1);
        py_ = Clamp(py_ + dy, 0, h_ - 1);
        Show(c);
        const int id = capture_ ? capture_ : At(px_, py_);
        if (id > 0) {
            App& a = app_[id - 1];
            const Rect cl = Client(a);
            if (capture_ || cl.Contains(px_, py_))
                Push(a, Event{ev::kMouseMove, a.handle, uint32_t(px_ - cl.x), uint32_t(py_ - cl.y), 0, 0, buttons_, now});
        }
    }
    // The buttons now held (bit 0 left): a press raises and focuses the
    // window under the pointer; its close box asks the window to close
    void Buttons(Canvas& c, uint8_t held, uint32_t now) {
        const uint8_t changed = held ^ buttons_;
        const uint8_t pressed = changed & held, released = changed & buttons_;
        buttons_ = held;
        if (pressed) {
            ++clicks_;
            const int id = At(px_, py_);
            if (id >= 0 && (id != Top() || !focus_)) Raise(c, id, now);
            if (id < 0 && focus_ && Top() >= 0) {      // the background: nobody has the focus
                focus_ = false;
                Focus(Top(), false, now);
                Hide(c);
                PaintFrame(c, Top());
                for (uint32_t i = Position(Top()) + 1; i < order_n_; ++i) PaintWindow(c, order_[i]);
                Show(c);
            }
            if (id > 0) {
                App& a = app_[id - 1];
                const Rect cl = Client(a);
                if (CloseBox(a).Contains(px_, py_)) {
                    Push(a, Event{ev::kClose, a.handle, 0, 0, 0, 0, 0, now});
                } else if (cl.Contains(px_, py_)) {
                    capture_ = id;
                    for (uint8_t b = 1; b < 8; b = uint8_t(b << 1))
                        if (pressed & b)
                            Push(a, Event{ev::kMouseDown, a.handle, uint32_t(px_ - cl.x), uint32_t(py_ - cl.y), 0, b, held, now});
                }
            }
        }
        if (released && capture_) {
            App& a = app_[capture_ - 1];
            const Rect cl = Client(a);
            for (uint8_t b = 1; b < 8; b = uint8_t(b << 1))
                if (released & b)
                    Push(a, Event{ev::kMouseUp, a.handle, uint32_t(px_ - cl.x), uint32_t(py_ - cl.y), 0, b, held, now});
            if (!held) capture_ = 0;
        }
    }

    // ---- drawing

    void DrawAll(Canvas& c) {
        Hide(c);
        Background(c);
        Show(c);
    }
    void Show(Canvas& c) {
        if (shown_) return;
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

    // ---- what the tests and the kernel's report look at

    int32_t X() const { return px_; }
    int32_t Y() const { return py_; }
    int Top() const { return order_n_ ? order_[order_n_ - 1] : -1; }
    bool TerminalActive() const { return Top() == 0 && focus_; }
    bool Focused() const { return focus_; }
    Rect Window() const { return term_; }
    Rect TerminalText() const { return Rect{term_.x + 10, term_.y + kTitleH + 8, int32_t(cols_) * kChar, int32_t(rows_) * kLineH}; }
    Rect AppFrame(uint32_t owner, uint32_t handle) { App* a = Find(owner, handle); return a ? a->frame : Rect{}; }
    Rect AppClient(uint32_t owner, uint32_t handle) { App* a = Find(owner, handle); return a ? Client(*a) : Rect{}; }
    Rect AppCloseBox(uint32_t owner, uint32_t handle) { App* a = Find(owner, handle); return a ? CloseBox(*a) : Rect{}; }
    uint32_t Rows() const { return rows_; }
    uint32_t Cols() const { return cols_; }
    uint32_t Clicks() const { return clicks_; }

private:
    static int32_t Clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }
    static uint32_t Mix(uint32_t a, uint32_t b, uint32_t t) {
        uint32_t out = 0;
        for (int sh = 0; sh <= 16; sh += 8) {
            const uint32_t x = (a >> sh) & 0xFF, y = (b >> sh) & 0xFF;
            out |= ((x * (255 - t) + y * t) / 255) << sh;
        }
        return out;
    }
    static Rect Client(const App& a) { return Rect{a.frame.x + 2, a.frame.y + kTitleH, int32_t(a.w), int32_t(a.h)}; }
    static Rect CloseBox(const App& a) {
        return Rect{a.frame.x + a.frame.w - kCloseBox - 4, a.frame.y + (kTitleH - kCloseBox) / 2, kCloseBox, kCloseBox};
    }
    Rect FrameOf(int id) const { return id == 0 ? term_ : app_[id - 1].frame; }
    static Rect Outer(const Rect& f) { return Rect{f.x - 1, f.y - 1, f.w + 2, f.h + 2}; }
    // The topmost window under a point, -1 for the background
    int At(int32_t x, int32_t y) const {
        for (int i = int(order_n_) - 1; i >= 0; --i)
            if (Outer(FrameOf(order_[i])).Contains(x, y)) return order_[i];
        return -1;
    }
    uint32_t Position(int id) const {
        uint32_t at = 0;
        while (at < order_n_ && order_[at] != id) ++at;
        return at;
    }
    void Push(App& a, const Event& e) {
        if (e.type == ev::kMouseMove && a.qn) {           // merged with a waiting move
            Event& last = a.q[(a.qh + a.qn - 1) % kQueue];
            if (last.type == ev::kMouseMove) { last = e; return; }
        }
        if (a.dropped && a.qn + 1 < kQueue) {
            a.q[(a.qh + a.qn) % kQueue] = Event{ev::kOverflow, a.handle, 0, 0, 0, 0, a.dropped, e.time_ms};
            ++a.qn;
            a.dropped = 0;
        }
        if (a.qn == kQueue) {
            if (e.type == ev::kKeyDown) ++a.dropped;
            return;
        }
        a.q[(a.qh + a.qn) % kQueue] = e;
        ++a.qn;
    }
    void RemoveFromOrder(int id) {
        uint32_t k = 0;
        for (uint32_t i = 0; i < order_n_; ++i)
            if (order_[i] != id) order_[k++] = order_[i];
        order_n_ = k;
    }
    void Focus(int id, bool in, uint32_t now) {
        if (id <= 0) return;
        App& a = app_[id - 1];
        Push(a, Event{in ? ev::kFocusIn : ev::kFocusOut, a.handle, 0, 0, 0, 0, 0, now});
    }
    void Raise(Canvas& c, int id, uint32_t now) {
        const int old = Top();
        const bool had = focus_;
        RemoveFromOrder(id);
        order_[order_n_++] = id;
        focus_ = true;
        if (old != id) {
            if (had) Focus(old, false, now);
            Focus(id, true, now);
        } else if (!had) {
            Focus(id, true, now);
        }
        Hide(c);
        if (old >= 0 && old != id) PaintFrame(c, old);   // its title turns inactive
        PaintWindow(c, id);
        Show(c);
    }
    // A window's whole content, then every window above it that overlaps
    void Repaint(Canvas& c, int id) {
        const uint32_t at = Position(id);
        if (at == order_n_) return;
        PaintWindow(c, id);
        for (uint32_t i = at + 1; i < order_n_; ++i)
            if (Outer(FrameOf(order_[i])).Overlaps(Outer(FrameOf(id)))) PaintWindow(c, order_[i]);
    }
    void Background(Canvas& c) {
        for (int32_t y = 0; y < h_; ++y) {
            const uint32_t t = uint32_t(y) * 255u / uint32_t(h_ > 1 ? h_ - 1 : 1);
            c.Fill(Rect{0, y, w_, 1}, Mix(color::kBackTop, color::kBackBottom, t));
        }
        c.Fill(Rect{0, 0, w_, kBarH}, color::kBar);
        c.Text(10, (kBarH - 16) / 2, "KOs", color::kBarText, 2);
        c.Text(10 + 4 * kChar, (kBarH - 8) / 2, bar_right_ ? bar_right_ : "x86-64", color::kBarText, 1);
        for (uint32_t i = 0; i < order_n_; ++i) PaintWindow(c, order_[i]);
    }
    void PaintFrame(Canvas& c, int id) {
        const Rect f = FrameOf(id);
        const bool active = Top() == id && focus_;
        c.Fill(Rect{f.x - 1, f.y - 1, f.w + 2, 1}, color::kBorder);
        c.Fill(Rect{f.x - 1, f.y + f.h, f.w + 2, 1}, color::kBorder);
        c.Fill(Rect{f.x - 1, f.y, 1, f.h}, color::kBorder);
        c.Fill(Rect{f.x + f.w, f.y, 1, f.h}, color::kBorder);
        c.Fill(Rect{f.x, f.y, f.w, kTitleH}, active ? color::kTitleActive : color::kTitleInactive);
        c.Text(f.x + 10, f.y + (kTitleH - 16) / 2, id == 0 ? title_ : app_[id - 1].title, color::kTitleText, 2,
               (f.w - 28 - kCloseBox) / kChar);
        if (id > 0) {
            const Rect b = CloseBox(app_[id - 1]);
            c.Fill(b, color::kClose);
            c.Glyph(b.x + 1, b.y + 1, 'x', color::kTitleText, 2);
        }
    }
    void PaintWindow(Canvas& c, int id) {
        PaintFrame(c, id);
        const Rect f = FrameOf(id);
        c.Fill(Rect{f.x, f.y + kTitleH, f.w, f.h - kTitleH}, color::kBody);
        if (id == 0) {
            DrawRows(c, 0, rows_ ? rows_ - 1 : 0);
            return;
        }
        const App& a = app_[id - 1];
        const Rect cl = Client(a);
        for (uint32_t y = 0; y < a.h; ++y) {
            const int32_t sy = cl.y + int32_t(y);
            if (sy < 0 || sy >= c.h) continue;
            for (uint32_t x = 0; x < a.w; ++x) c.Put(cl.x + int32_t(x), sy, a.pixels[y * a.w + x] & 0x00FFFFFFu);
        }
    }
    void PaintTerminal(Canvas& c) { Repaint(c, 0); }
    void DrawRows(Canvas& c, uint32_t first, uint32_t last) {
        const Rect t = TerminalText();
        for (uint32_t r = first; r <= last && r < rows_; ++r) {
            const int32_t y = t.y + int32_t(r) * kLineH;
            c.Fill(Rect{t.x - 2, y, t.w + 4, kLineH}, color::kBody);
            for (uint32_t col = 0; col < cols_; ++col)
                if (cells_[r][col] != ' ') c.Glyph(t.x + int32_t(col) * kChar, y, cells_[r][col], color::kText, kScale);
            if (r == cy_) c.Fill(Rect{t.x + int32_t(cx_) * kChar, y + kChar - 2, kChar - 2, 3}, color::kInput);
        }
    }
    // Rows [first, last] of the terminal, then the windows above that cover them
    void PaintRows(Canvas& c, uint32_t first, uint32_t last) {
        const uint32_t at = Position(0);
        if (at == order_n_) return;
        DrawRows(c, first, last);
        const Rect t = TerminalText();
        const Rect band{t.x - 2, t.y + int32_t(first) * kLineH, t.w + 4, int32_t(last - first + 1) * kLineH};
        for (uint32_t i = at + 1; i < order_n_; ++i)
            if (Outer(FrameOf(order_[i])).Overlaps(band)) PaintWindow(c, order_[i]);
    }
    // One character into the grid: true when it scrolled
    bool Put(char ch) {
        bool scrolled = false;
        auto newline = [&]() {
            cx_ = 0;
            if (++cy_ >= rows_) {
                for (uint32_t r = 1; r < rows_; ++r)
                    for (uint32_t i = 0; i < cols_; ++i) cells_[r - 1][i] = cells_[r][i];
                for (uint32_t i = 0; i < cols_; ++i) cells_[rows_ - 1][i] = ' ';
                cy_ = rows_ - 1;
                scrolled = true;
            }
        };
        if (ch == '\n') newline();
        else if (ch == '\r') cx_ = 0;
        else if (ch == '\b') {
            if (cx_) cells_[cy_][--cx_] = ' ';
        } else if (ch == '\t') {
            do { cells_[cy_][cx_++] = ' '; } while (cx_ % 4 && cx_ < cols_);
            if (cx_ >= cols_) newline();
        } else {
            cells_[cy_][cx_++] = (ch >= 32 && ch < 127) ? ch : '?';
            if (cx_ >= cols_) newline();
        }
        return scrolled;
    }

    int32_t w_ = 0, h_ = 0;
    const char* title_ = "";
    const char* bar_right_ = nullptr;
    Rect term_;
    uint32_t cols_ = 0, rows_ = 0, cx_ = 0, cy_ = 0;
    char cells_[kMaxRows][kMaxCols] = {};
    char line_[kLineMax] = {};
    uint32_t line_n_ = 0;
    char lines_[kLines][kLineMax] = {};
    uint32_t lines_h_ = 0, lines_n_ = 0;
    App app_[kApps];
    int order_[kApps + 1] = {};
    uint32_t order_n_ = 0;
    uint32_t next_handle_ = 1;
    int32_t px_ = 0, py_ = 0;
    uint8_t buttons_ = 0;
    int capture_ = 0;
    uint32_t clicks_ = 0;
    bool shown_ = false;
    bool focus_ = true;
    uint32_t under_[kPointerW * kPointerH] = {};
};

}  // namespace kos::x64gfx
