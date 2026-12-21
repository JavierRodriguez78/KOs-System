#include <graphics/terminal.hpp>
#include <kos/user_process_monitor.h>
#include <graphics/font8x8_basic.hpp>
#include <graphics/font8x16_basic.hpp>
#include <ui/framework.hpp>
#include <lib/string.hpp>
#include <memory/heap.hpp>
#include <process/scheduler.hpp>

using namespace kos::gfx;
using namespace kos::ui;
using namespace kos::lib;
using namespace kos::memory;

namespace kos { namespace gfx {

namespace {

struct Cell { char ch; uint8_t fg; uint8_t bg; };

constexpr uint32_t kScrollbackScreens = 8;
constexpr uint32_t kMaxTerminalBufferBytes = 4u * 1024u * 1024u;
constexpr uint32_t kCellBytes = sizeof(Cell);
constexpr uint32_t kMaxTerminalCells = kMaxTerminalBufferBytes / kCellBytes;

struct TerminalBufferLayout {
    uint32_t capacityRows;
    uint32_t bytes;
};

constexpr TerminalBufferLayout terminal_buffer_layout(uint32_t cols, uint32_t rows) {
    // Bound the products before multiplying. The per-terminal ceiling also
    // leaves room for heap overhead and bounds the 32-bit cell indices.
    if (!cols || !rows || rows > kMaxTerminalCells / cols / kScrollbackScreens) {
        return {0, 0};
    }
    const uint32_t capacityRows = rows * kScrollbackScreens;
    return {capacityRows, cols * capacityRows * kCellBytes};
}

constexpr uint32_t kMaxRowsForOneColumn = kMaxTerminalCells / kScrollbackScreens;
static_assert(terminal_buffer_layout(80, 25).capacityRows == 200);
static_assert(terminal_buffer_layout(80, 25).bytes == 80u * 200u * kCellBytes);
static_assert(terminal_buffer_layout(0, 25).bytes == 0);
static_assert(terminal_buffer_layout(80, 0).bytes == 0);
static_assert(terminal_buffer_layout(1, kMaxRowsForOneColumn).bytes != 0);
static_assert(terminal_buffer_layout(1, kMaxRowsForOneColumn + 1).bytes == 0);
static_assert(terminal_buffer_layout(kMaxRowsForOneColumn + 1, 1).bytes == 0);

struct Term {
    bool used;
    bool active;
    uint32_t windowId;
    Cell* buffer;
    uint32_t cols, rows;
    uint32_t capacityRows;   // stored rows (scrollback)
    uint32_t firstRow;       // oldest physical row in the ring
    uint32_t cursorCol, cursorRow;
    uint8_t fg, bg;
    uint32_t scrollOffset;   // rows scrolled back from the cursor-following view
    uint32_t panelOwner;
    uint16_t panel[KOS_TOP_COLS * KOS_TOP_ROWS];
};

Term g_terms[Terminal::kMaxTerminals];
volatile uint32_t g_version = 0;
bool g_tallFont = true;
int32_t g_override = Terminal::kNone;   // Target scope

constexpr uint32_t kScrollbarTrack = 0xFF1F2A38u;
constexpr uint32_t kScrollbarThumb = 0xFF9BAFC7u;
constexpr uint32_t kScrollbarDragging = 0xFFCBDEEFu;
uint32_t g_scroll_hover = 0, g_scroll_drag = 0;
int g_scroll_grip = 0;

// Output owner of each thread (a shell and the commands it starts).
struct Binding { uint32_t tid; int32_t term; bool dead; };
constexpr uint32_t kMaxBindings = 64;
Binding g_bind[kMaxBindings];
uint32_t g_bind_next = 0;

struct IrqOff {
    uint32_t f;
    IrqOff() { asm volatile("pushf; pop %0; cli" : "=r"(f) :: "memory"); }
    ~IrqOff() { if (f & 0x200) asm volatile("sti" ::: "memory"); }
};

Term* get(int32_t t) {
    if (t < 0 || t >= Terminal::kMaxTerminals || !g_terms[t].used) return nullptr;
    return &g_terms[t];
}

uint32_t current_tid() {
    using kos::process::g_scheduler;
    if (!g_scheduler) return 0;
    auto* cur = g_scheduler->GetCurrentTask();
    return cur ? cur->task_id : 0;
}

Cell* row_at(const Term& t, uint32_t logical) {
    return &t.buffer[((t.firstRow + logical) % t.capacityRows) * t.cols];
}

void clear_term(Term& t) {
    const uint32_t count = t.cols * t.capacityRows;
    for (uint32_t i = 0; i < count; ++i) { t.buffer[i].ch = ' '; t.buffer[i].fg = t.fg; t.buffer[i].bg = t.bg; }
    t.firstRow = t.cursorCol = t.cursorRow = t.scrollOffset = 0;
}

void advance_row(Term& t) {
    if (++t.cursorRow >= t.capacityRows) {
        t.cursorRow = t.capacityRows - 1;
        t.firstRow = (t.firstRow + 1) % t.capacityRows;
        Cell* last = row_at(t, t.cursorRow);
        for (uint32_t c = 0; c < t.cols; ++c) last[c] = {' ', t.fg, t.bg};
    }
    // While browsing, keep the visible rows anchored until newer output
    // actually evicts them. A zero offset tracks the live cursor.
    if (t.scrollOffset && t.scrollOffset < t.capacityRows) ++t.scrollOffset;
}

void put_char(Term& t, int8_t ch) {
    if (ch == '\n') { t.cursorCol = 0; advance_row(t); return; }
    if (ch == '\r') { t.cursorCol = 0; return; }
    if (ch == '\t') { for (int i = 0; i < 4; ++i) put_char(t, ' '); return; }
    if (ch == '\b') { if (t.cursorCol > 0) --t.cursorCol; return; }
    if (t.cursorCol >= t.cols) { t.cursorCol = 0; advance_row(t); }
    row_at(t, t.cursorRow)[t.cursorCol++] = {(char)ch, t.fg, t.bg};
    if (t.cursorCol >= t.cols) { t.cursorCol = 0; advance_row(t); }
}

uint32_t visible_rows(const Term& t, const kos::gfx::WindowDesc& desc) {
    constexpr uint32_t top = kos::ui::TitleBarHeight() + Terminal::kTabBarHeight;
    const uint32_t height = desc.h > top + 1 ? desc.h - top - 1 : 0;
    const uint32_t rows = height / (g_tallFont ? 16u : 8u);
    return rows < t.rows ? rows : t.rows;
}

} // namespace

// Some 8x16 bitmap sources encode leftmost pixel in MSB (bit7). Our rasterizer expects LSB-left.
// Set this flag according to the font data orientation.
static constexpr bool kFont8x16IsLSBLeft = false; // current kFont8x16Basic values are MSB-left style

static inline uint8_t reverseBits8(uint8_t v) {
    // Bit-reverse 8-bit value (01234567 -> 76543210)
    v = (uint8_t)(((v & 0xF0u) >> 4) | ((v & 0x0Fu) << 4));
    v = (uint8_t)(((v & 0xCCu) >> 2) | ((v & 0x33u) << 2));
    v = (uint8_t)(((v & 0xAAu) >> 1) | ((v & 0x55u) << 1));
    return v;
}

static inline void DrawGlyph8x8WithOrientation(uint32_t gx, uint32_t gy, const uint8_t* glyph8, uint32_t fg, uint32_t bg, bool isLSBLeft) {
    if (isLSBLeft) {
        kos::gfx::Compositor::DrawGlyph8x8(gx, gy, glyph8, fg, bg);
    } else {
        uint8_t tmp[8];
        for (int r = 0; r < 8; ++r) tmp[r] = reverseBits8(glyph8[r]);
        kos::gfx::Compositor::DrawGlyph8x8(gx, gy, tmp, fg, bg);
    }
}

static inline uint32_t vgaColorToRGB(uint8_t c) {
    // Simple 16-color palette mapping (rough approximations)
    switch (c & 0x0F) {
        case 0: return 0xFF0E131Bu; // black (theme background)
        case 1: return 0xFF0000AAu; // blue
        case 2: return 0xFF00AA00u; // green
        case 3: return 0xFF00AAAAu; // cyan
        case 4: return 0xFFAA0000u; // red
        case 5: return 0xFFAA00AAu; // magenta
        case 6: return 0xFFAA5500u; // brown/dk yellow
        case 7: return 0xFFCBD5E1u; // light gray (default text)
        case 8: return 0xFF555555u; // dark gray
        case 9: return 0xFF5555FFu; // light blue
        case 10: return 0xFF55FF55u; // light green
        case 11: return 0xFF55FFFFu; // light cyan
        case 12: return 0xFFFF5555u; // light red
        case 13: return 0xFFFF55FFu; // light magenta
        case 14: return 0xFFFFFF55u; // yellow
        case 15: return 0xFFFFFFFFu; // white
    }
    return 0xFF000000u;
}

int32_t Terminal::Create(uint32_t winId, uint32_t cols, uint32_t rows, bool useTallFont) {
    if (!winId) return kNone;
    const auto layout = terminal_buffer_layout(cols, rows);
    if (!layout.bytes) return kNone;
    int32_t slot = kNone;
    {
        IrqOff g;
        for (int32_t i = 0; i < kMaxTerminals; ++i) if (!g_terms[i].used) { slot = i; break; }
        if (slot == kNone) return kNone;
        uint32_t count = 0;
        for (const auto& sibling : g_terms) if (sibling.used && sibling.windowId == winId) ++count;
        if (count >= kTabsPerWindow) return kNone;
        g_terms[slot].active = count == 0;
        g_terms[slot].used = true;          // reserve
        g_terms[slot].windowId = 0;
    }
    Term& t = g_terms[slot];
    t.cols = cols; t.rows = rows;
    t.capacityRows = layout.capacityRows;
    t.fg = 7; t.bg = 0;
    t.panelOwner = 0;
    t.buffer = (Cell*)Heap::Alloc(layout.bytes);
    if (!t.buffer) { IrqOff g; t.used = false; return kNone; }
    clear_term(t);
    g_tallFont = useTallFont;
    { IrqOff g; t.windowId = winId; ++g_version; }
    return slot;
}

void Terminal::Destroy(int32_t term) {
    Cell* buf = nullptr;
    {
        IrqOff g;
        Term* t = get(term);
        if (!t) return;
        buf = t->buffer;
        t->used = false; t->windowId = 0; t->buffer = nullptr; t->panelOwner = 0;
        for (uint32_t i = 0; i < kMaxBindings; ++i)
            if (g_bind[i].tid && g_bind[i].term == term) g_bind[i].dead = true;
        ++g_version;
    }
    if (buf) Heap::Free(buf);
}

int32_t Terminal::ForWindow(uint32_t winId) {
    if (!winId) return kNone;
    for (int32_t i = 0; i < kMaxTerminals; ++i)
        if (g_terms[i].used && g_terms[i].active && g_terms[i].windowId == winId) return i;
    return kNone;
}

uint32_t Terminal::WindowOf(int32_t term) {
    Term* t = get(term);
    return t ? t->windowId : 0;
}

bool Terminal::SelectTab(int32_t term) {
    IrqOff guard;
    Term* selected = get(term);
    if (!selected || !selected->windowId) return false;
    for (auto& sibling : g_terms)
        if (sibling.used && sibling.windowId == selected->windowId)
            sibling.active = &sibling == selected;
    if (g_scroll_drag == selected->windowId) g_scroll_drag = 0;
    ++g_version;
    return true;
}

bool Terminal::DetachTab(int32_t term) {
    IrqOff guard;
    Term* tab = get(term);
    if (!tab || !tab->windowId) return false;
    const auto window = tab->windowId;
    tab->windowId = 0;
    tab->active = false;
    tab->panelOwner = 0;
    for (auto& binding : g_bind)
        if (binding.tid && binding.term == term) binding.dead = true;
    if (ForWindow(window) == kNone) {
        for (int32_t i = 0; i < kMaxTerminals; ++i)
            if (get(i) && g_terms[i].windowId == window) { SelectTab(i); break; }
    }
    ++g_version;
    return true;
}

namespace {
struct TabStrip {
    int32_t tabs[Terminal::kTabsPerWindow];
    uint32_t count = 0;
    uint32_t width = 0;
};
TabStrip strip_for(uint32_t window, uint32_t width) {
    TabStrip strip{};
    for (int32_t i = 0; i < Terminal::kMaxTerminals && strip.count < Terminal::kTabsPerWindow; ++i)
        if (Terminal::WindowOf(i) == window) strip.tabs[strip.count++] = i;
    const uint32_t available = width > 28 ? width - 28 : 0;
    strip.width = strip.count ? available / strip.count : 0;
    if (strip.width > 116) strip.width = 116;
    return strip;
}
}

int32_t Terminal::TabAt(uint32_t winId, int x, int y, bool& close) {
    close = false;
    kos::gfx::WindowDesc d{};
    if (x < 0 || y < 0 || ForWindow(winId) == kNone || !kos::ui::GetWindowDesc(winId, d)) return kNone;
    const uint32_t top = d.y + kos::ui::TitleBarHeight();
    if (uint32_t(x) <= d.x || uint32_t(x) >= d.x + d.w - 1 ||
        uint32_t(y) < top || uint32_t(y) >= top + kTabBarHeight) return kNone;
    const TabStrip strip = strip_for(winId, d.w);
    const uint32_t pos = uint32_t(x) - d.x - 1;
    const uint32_t end = strip.count * strip.width;
    if (pos >= end)
        return pos < end + 24 && strip.count < kTabsPerWindow && Count() < kMaxTerminals
            ? kNewTab : kTabStrip;
    const uint32_t index = pos / strip.width;
    close = strip.count > 1 && strip.width >= 48 && pos % strip.width >= strip.width - 18;
    return strip.tabs[index];
}

int32_t Terminal::Count() {
    int32_t n = 0;
    for (int32_t i = 0; i < kMaxTerminals; ++i) if (g_terms[i].used && g_terms[i].windowId) ++n;
    return n;
}

#ifdef KOS_RING3_PROCESS_TEST
bool Terminal::TestContains(int32_t term, const char* text) {
    IrqOff guard;
    const auto* t = get(term);
    if (!t || !t->buffer || !text || !*text) return false;
    const uint32_t count = t->cols * t->capacityRows;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t n = 0;
        while (n < count - i && text[n] && text[n] == t->buffer[i + n].ch) ++n;
        if (!text[n]) return true;
    }
    return false;
}
#endif

void Terminal::BindThread(uint32_t threadId, int32_t term) {
    if (!threadId) return;
    IrqOff g;
    const bool dead = term != kNone && !WindowOf(term);
    for (uint32_t i = 0; i < kMaxBindings; ++i)
        if (g_bind[i].tid == threadId) { g_bind[i].term = term; g_bind[i].dead = dead; return; }
    Binding& b = g_bind[g_bind_next];
    g_bind_next = (g_bind_next + 1) % kMaxBindings;
    b.tid = threadId; b.term = term; b.dead = dead;
}

int32_t Terminal::ThreadTerminal(uint32_t threadId) {
    if (!threadId) return kNone;
    for (uint32_t i = 0; i < kMaxBindings; ++i)
        if (g_bind[i].tid == threadId && !g_bind[i].dead) return g_bind[i].term;
    return kNone;
}

int32_t Terminal::Current() {
    if (g_override != kNone) return get(g_override) ? g_override : kNone;
    const uint32_t tid = current_tid();
    if (tid) {
        for (uint32_t i = 0; i < kMaxBindings; ++i) {
            if (g_bind[i].tid != tid) continue;
            if (g_bind[i].dead) return kNone;           // its terminal was closed
            if (get(g_bind[i].term)) return g_bind[i].term;
            break;
        }
    }
    // Unbound: the focused terminal, else the first open one.
    const int32_t f = ForWindow(kos::ui::GetFocusedWindow());
    if (f != kNone) return f;
    for (int32_t i = 0; i < kMaxTerminals; ++i) if (g_terms[i].used && g_terms[i].windowId) return i;
    return kNone;
}

Terminal::Target::Target(int32_t term) {
    asm volatile("pushf; pop %0; cli" : "=r"(flags_) :: "memory");
    prev_ = g_override;
    g_override = term;
}

Terminal::Target::~Target() {
    g_override = prev_;
    if (flags_ & 0x200) asm volatile("sti" ::: "memory");
}

uint32_t Terminal::ContentVersion() { return g_version; }

bool Terminal::Initialize(uint32_t winId, uint32_t cols, uint32_t rows, bool useTallFont) {
    if (ForWindow(winId) != kNone) return true;
    return Create(winId, cols, rows, useTallFont) != kNone;
}

void Terminal::Shutdown() {
    for (int32_t i = 0; i < kMaxTerminals; ++i) Destroy(i);
}

bool Terminal::IsActive() { return Count() > 0; }

uint32_t Terminal::GetWindowId() { return WindowOf(Current()); }

void Terminal::SetWindow(uint32_t wid) {
    IrqOff g;
    Term* t = get(Current());
    if (t) { t->windowId = wid; ++g_version; }
}

// Runtime tall font toggle API (simple): adjust flag via public method; caller may Clear() for visual reset
extern "C" void Terminal_SetTallFont(int enable) {
    Terminal::SetTallFont(enable != 0);
}

void Terminal::SetTallFont(bool enable) { g_tallFont = enable; ++g_version; }
bool Terminal::TallFont() { return g_tallFont; }

namespace {
// Quarter masks of the block characters, by byte (0: not a block)
constexpr uint8_t kQuarterBytes[16] = {
    ' ', 0xF5, 0xF6, 0xDF, 0xF7, 0xDD, 0xF8, 0xF9, 0xFA, 0xFB, 0xDE, 0xFC, 0xDC, 0xFD, 0xFE, 0xDB,
};
uint8_t quarters_of(uint8_t code) {
    if (code < 0x80) return 0;
    for (uint8_t m = 1; m < 16; ++m)
        if (kQuarterBytes[m] == code) return m;
    return 0;
}
}  // namespace

uint8_t Terminal::QuarterChar(uint8_t mask) { return kQuarterBytes[mask & 15]; }

void Terminal::Clear() {
    IrqOff g;
    ++g_version;
    Term* t = get(Current());
    if (t) clear_term(*t);
}

bool Terminal::ClearBound() {
    IrqOff g;
    auto* t = get(ThreadTerminal(current_tid()));
    if (!t || !t->windowId) return false;
    clear_term(*t);
    ++g_version;
    return true;
}

void Terminal::SetColor(uint8_t fg, uint8_t bg) {
    IrqOff g;
    Term* t = get(Current());
    if (t) { t->fg = (fg & 0x0F); t->bg = (bg & 0x0F); }
}

void Terminal::MoveCursor(uint32_t col, uint32_t row) {
    IrqOff g;
    ++g_version;
    Term* t = get(Current());
    if (!t) return;
    if (col >= t->cols) col = t->cols - 1;
    if (row >= t->capacityRows) row = t->capacityRows - 1;
    t->cursorCol = col;
    t->cursorRow = row;
}


void Terminal::GetSize(uint32_t& outCols, uint32_t& outRows) {
    Term* t = get(Current());
    outCols = t ? t->cols : 80;
    outRows = t ? t->rows : 25;
}

void Terminal::PutChar(int8_t ch) {
    IrqOff g;
    ++g_version;
    Term* t = get(Current());
    if (t) put_char(*t, ch);
}

bool Terminal::WriteForWindow(int32_t term, uint32_t window, const char* text, uint32_t n) {
    IrqOff g;
    Term* t = get(term);
    if (!t || !window || t->windowId != window || ThreadTerminal(current_tid()) != term)
        return false;
    ++g_version;
    for (uint32_t i = 0; i < n; ++i) put_char(*t, text[i]);
    return true;
}

void Terminal::Write(const int8_t* s) {
    if (!s) return;
    IrqOff g;
    ++g_version;
    Term* t = get(Current());
    if (!t) return;
    while (*s) put_char(*t, *s++);
}

void Terminal::Screen(const uint16_t* cells, uint32_t cols, uint32_t rows) {
    if (!cells) return;
    IrqOff g;
    ++g_version;
    Term* t = get(Current());
    if (!t) return;
    const uint32_t total = t->cols * t->capacityRows;
    for (uint32_t i = 0; i < total; ++i) { t->buffer[i].ch = ' '; t->buffer[i].fg = 7; t->buffer[i].bg = 0; }
    const uint32_t h = rows < t->rows ? rows : t->rows;
    const uint32_t w = cols < t->cols ? cols : t->cols;
    for (uint32_t r = 0; r < h; ++r)
        for (uint32_t c = 0; c < w; ++c) {
            const uint16_t v = cells[r * cols + c];
            Cell& d = t->buffer[r * t->cols + c];
            d.ch = (char)(v & 0xFF);
            d.fg = (uint8_t)((v >> 8) & 0x0F);
            d.bg = (uint8_t)((v >> 12) & 0x0F);
        }
    t->firstRow = t->scrollOffset = 0;
    t->cursorRow = 0;
    t->cursorCol = t->cols;      // off screen: no cursor block
}

bool Terminal::TopPanelSize(int32_t term, uint32_t window, uint32_t& cols, uint32_t& rows) {
    IrqOff g;
    const auto* t = get(term);
    kos::gfx::WindowDesc d{};
    if (!window || !t || t->windowId != window || !kos::ui::GetWindowDesc(window, d)) return false;
    cols = d.w / 8;
    if (cols > t->cols) cols = t->cols;
    if (cols > KOS_TOP_COLS) cols = KOS_TOP_COLS;
    rows = visible_rows(*t, d);
    if (rows > KOS_TOP_ROWS) rows = KOS_TOP_ROWS;
    return cols != 0 && rows != 0;
}

bool Terminal::ShowTopPanel(int32_t term, uint32_t window, uint32_t owner, const uint16_t* cells) {
    IrqOff g;
    auto* t = get(term);
    if (!window || !owner || !cells || !t || t->windowId != window ||
        ThreadTerminal(owner) != term || (t->panelOwner && t->panelOwner != owner)) return false;
    for (uint32_t i = 0; i < KOS_TOP_COLS * KOS_TOP_ROWS; ++i) t->panel[i] = cells[i];
    t->panelOwner = owner;
    ++g_version;
    return true;
}

void Terminal::HideTopPanel(int32_t term, uint32_t window, uint32_t owner) {
    IrqOff g;
    auto* t = get(term);
    if (!window || !owner || !t || t->windowId != window || t->panelOwner != owner) return;
    t->panelOwner = 0;
    ++g_version;
}

namespace {
struct Scrollbar {
    int x, y, height, thumb, offset;
    uint32_t history;
    static constexpr int width = 6;
    bool Near(int mx, int my) const {
        return mx >= x - 10 && mx < x + width + 5 && my >= y && my < y + height;
    }
};

bool scrollbar(const Term& t, const kos::gfx::WindowDesc& desc, Scrollbar& out) {
    constexpr uint32_t title = kos::ui::TitleBarHeight() + Terminal::kTabBarHeight;
    const auto rows = visible_rows(t, desc);
    const auto total = t.cursorRow + 1u;
    if (t.panelOwner || !rows || total <= rows || desc.w < 36 || desc.h < title + 30) return false;
    const int height = static_cast<int>(desc.h - title - 12);
    int thumb = static_cast<int>(static_cast<uint64_t>(height) * rows / total);
    if (thumb < 18) thumb = 18;
    if (thumb >= height) thumb = height - 1;
    const auto history = total - rows;
    const auto back = t.scrollOffset < history ? t.scrollOffset : history;
    const int offset = static_cast<int>(static_cast<uint64_t>(height - thumb) * (history - back) / history);
    // Keep the track just inside the window's resize gutter.
    out = {static_cast<int>(desc.x + desc.w) - 16, static_cast<int>(desc.y + title) + 6,
           height, thumb, offset, history};
    return true;
}

void paint_scrollbar(const Term& t, const kos::gfx::WindowDesc& desc) {
    if (g_scroll_hover != t.windowId && g_scroll_drag != t.windowId) return;
    Scrollbar s{};
    if (!scrollbar(t, desc, s)) return;
    Compositor::FillRect(s.x, s.y, Scrollbar::width, s.height, kScrollbarTrack);
    Compositor::FillRect(s.x, s.y + s.offset, Scrollbar::width, s.thumb,
                         g_scroll_drag == t.windowId ? kScrollbarDragging : kScrollbarThumb);
}

void drag_scrollbar(Term& t, const Scrollbar& s, int y) {
    const int travel = s.height - s.thumb;
    int pos = y - s.y - g_scroll_grip;
    if (pos < 0) pos = 0;
    if (pos > travel) pos = travel;
    const uint32_t top = static_cast<uint32_t>(
        (static_cast<uint64_t>(pos) * s.history + travel / 2) / travel);
    const uint32_t back = s.history - top;
    if (t.scrollOffset != back) {
        t.scrollOffset = back;
        ++g_version;
    }
}
} // namespace

bool Terminal::ScrollbarCaptured() { return g_scroll_drag != 0; }

bool Terminal::UpdateScrollbar(uint32_t hoverWindow, int x, int y, bool left, bool pressed) {
    IrqOff guard;
    const uint32_t old_hover = g_scroll_hover, old_drag = g_scroll_drag;
    Scrollbar s{};
    kos::gfx::WindowDesc d{};
    Term* hover = get(ForWindow(hoverWindow));
    const bool near = hover && kos::ui::GetWindowDesc(hoverWindow, d) && scrollbar(*hover, d, s) && s.Near(x, y);
    g_scroll_hover = near ? hoverWindow : 0;
    if (old_drag) {
        auto* drag = get(ForWindow(old_drag));
        if (drag && kos::ui::GetWindowState(old_drag) != kos::ui::WindowState::Minimized &&
            kos::ui::GetWindowDesc(old_drag, d) && scrollbar(*drag, d, s)) {
            drag_scrollbar(*drag, s, y);
        }
        if (!left) g_scroll_drag = 0;
    } else if (near && pressed) {
        g_scroll_drag = hoverWindow;
        const int grip = y - s.y - s.offset;
        g_scroll_grip = grip >= 0 && grip < s.thumb ? grip : s.thumb / 2;
        kos::ui::BringToFront(hoverWindow);
        kos::ui::SetFocusedWindow(hoverWindow);
        if (grip < 0 || grip >= s.thumb) drag_scrollbar(*hover, s, y);
    }
    if (old_hover != g_scroll_hover || old_drag != g_scroll_drag) ++g_version;
    return old_drag || g_scroll_drag;
}

void Terminal::Render() { RenderWindow(GetWindowId()); }

void Terminal::RenderWindow(uint32_t winId) {
    Term* tp = get(ForWindow(winId));
    if (!tp || !tp->buffer) return;
    const Term& t = *tp;
    kos::gfx::WindowDesc desc; if (!kos::ui::GetWindowDesc(winId, desc)) return;
    // Client area (below the ~18 px title bar)
    uint32_t clientX = desc.x;
    const uint32_t tabY = desc.y + kos::ui::TitleBarHeight();
    const uint32_t clientY = tabY + kTabBarHeight;
    uint32_t clientW = desc.w;
    const uint32_t chrome = kos::ui::TitleBarHeight() + kTabBarHeight;
    const uint32_t clientH = desc.h > chrome ? desc.h - chrome : 0;
    const auto strip = strip_for(winId, desc.w);
    Compositor::FillRect(clientX + 1, tabY, clientW > 2 ? clientW - 2 : 0, kTabBarHeight, 0xFF202C3Au);
    const auto glyph = [&](uint32_t x, char c, uint32_t color) {
        Compositor::DrawGlyph8x8(x, tabY + 8, kFont8x8Basic[c - 32], color, 0);
    };
    for (uint32_t i = 0; i < strip.count && strip.width >= 16; ++i) {
        const auto x = clientX + 1 + i * strip.width;
        const bool active = strip.tabs[i] == ForWindow(winId);
        const uint32_t fg = active ? 0xFFF1F5F9u : 0xFFCBD5E1u;
        Compositor::FillRect(x, tabY + 2, strip.width - 1, kTabBarHeight - 3,
                             active ? 0xFF34445Au : 0xFF283648u);
        if (active) Compositor::FillRect(x, tabY + kTabBarHeight - 2, strip.width - 1, 2, 0xFF5EEAD4u);
        if (strip.width >= 64) {
            glyph(x + 6, 'T', fg); glyph(x + 14, 'a', fg); glyph(x + 22, 'b', fg);
            glyph(x + 38, char('1' + i), fg);
        } else glyph(x + 5, char('1' + i), fg);
        if (strip.count > 1 && strip.width >= 48) glyph(x + strip.width - 14, 'x', fg);
    }
    if (strip.count < kTabsPerWindow && Count() < kMaxTerminals && clientW >= 28) {
        glyph(clientX + 9 + strip.count * strip.width, '+', 0xFFF1F5F9u);
    }
    if (clientH == 0) return;
    const uint32_t cw = 8; const uint32_t ch = g_tallFont ? 16u : 8u;
    const uint32_t visibleRows = visible_rows(t, desc);
    const uint32_t maxCols = clientW / cw;
    if (!visibleRows || !maxCols) return;
    // Follow the cursor; scrollOffset is how many rows the user scrolled back.
    uint32_t followStart = (t.cursorRow + 1 > visibleRows) ? (t.cursorRow + 1 - visibleRows) : 0;
    uint32_t back = (t.scrollOffset < followStart) ? t.scrollOffset : followStart;
    uint32_t startRow = followStart - back;
    uint32_t cols = (t.cols < maxCols ? t.cols : maxCols);
    for (uint32_t r = 0; r < visibleRows; ++r) {
        const auto* row = row_at(t, startRow + r);
        for (uint32_t c = 0; c < cols; ++c) {
            const uint16_t p = t.panelOwner && r < KOS_TOP_ROWS && c < KOS_TOP_COLS
                ? t.panel[r * KOS_TOP_COLS + c] : 0x0720;
            const Cell cell = t.panelOwner
                ? Cell{char(p & 255), uint8_t((p >> 8) & 15), uint8_t(p >> 12)}
                : row[c];
            uint32_t fgRGB = vgaColorToRGB(cell.fg);
            // Default backgrounds let the composited window body show through.
            uint32_t bgRGB = cell.bg == 0 ? 0 : vgaColorToRGB(cell.bg);
            char chv = cell.ch;
            uint32_t gx = clientX + c * cw;
            uint32_t gy = clientY + r * ch;
            if (const uint8_t q = quarters_of((uint8_t)cell.ch)) {
                // A block: each half of the cell's height shows two quarters
                // (LSB is the leftmost pixel)
                const uint8_t upper = (uint8_t)((q & 1 ? 0x0F : 0) | (q & 2 ? 0xF0 : 0));
                const uint8_t lower = (uint8_t)((q & 4 ? 0x0F : 0) | (q & 8 ? 0xF0 : 0));
                uint8_t top[8], bottom[8];
                for (int i = 0; i < 8; ++i) {
                    top[i] = g_tallFont ? upper : (i < 4 ? upper : lower);
                    bottom[i] = lower;
                }
                kos::gfx::Compositor::DrawGlyph8x8(gx, gy, top, fgRGB, bgRGB);
                if (g_tallFont) kos::gfx::Compositor::DrawGlyph8x8(gx, gy + 8, bottom, fgRGB, bgRGB);
                continue;
            }
            if (chv < 32 || chv > 127) chv = '?';
            const uint8_t* glyph8 = kFont8x8Basic[chv - 32];
            if (g_tallFont) {
                // Scale the 8x8 glyph 2x vertically: each source row twice.
                uint8_t top[8], bottom[8];
                for (int i = 0; i < 4; ++i) {
                    top[2*i] = top[2*i+1] = glyph8[i];
                    bottom[2*i] = bottom[2*i+1] = glyph8[4+i];
                }
                kos::gfx::Compositor::DrawGlyph8x8(gx, gy,      top,    fgRGB, bgRGB);
                kos::gfx::Compositor::DrawGlyph8x8(gx, gy + 8,  bottom, fgRGB, bgRGB);
            } else {
                kos::gfx::Compositor::DrawGlyph8x8(gx, gy, glyph8, fgRGB, bgRGB);
            }
        }
    }
    // Cursor: inverse block, only at the live prompt in the focused terminal.
    if (!t.panelOwner && !back && t.cursorCol < t.cols && kos::ui::GetFocusedWindow() == winId &&
        t.cursorRow >= startRow && t.cursorRow < startRow + visibleRows && t.cursorCol < cols) {
        uint32_t gx = clientX + t.cursorCol * cw;
        uint32_t gy = clientY + (t.cursorRow - startRow) * ch;
        uint32_t fg = vgaColorToRGB(t.bg);
        uint32_t bg = vgaColorToRGB(t.fg);
        static const uint8_t space[8] = {0,0,0,0,0,0,0,0};
        if (g_tallFont) {
            kos::gfx::Compositor::DrawGlyph8x8(gx, gy,     space, fg, bg);
            kos::gfx::Compositor::DrawGlyph8x8(gx, gy + 8, space, fg, bg);
        } else {
            kos::gfx::Compositor::DrawGlyph8x8(gx, gy, space, fg, bg);
        }
    }
    paint_scrollbar(t, desc);
}

namespace {
// Move the view `step` rows (0: a page) towards older or newer output
void scroll_by(Term& t, bool older, uint32_t step) {
    kos::gfx::WindowDesc desc{};
    if (!kos::ui::GetWindowDesc(t.windowId, desc)) return;
    const auto rows = visible_rows(t, desc);
    if (!rows) return;
    const auto page = step ? step : (rows > 1 ? rows - 1 : 1);
    const auto maxBack = t.cursorRow + 1 > rows ? t.cursorRow + 1 - rows : 0;
    const auto back = t.scrollOffset < maxBack ? t.scrollOffset : maxBack;
    const auto top = back + page < maxBack ? back + page : maxBack;
    const auto next = older ? top : (back > page ? back - page : 0);
    if (t.scrollOffset != next) {
        t.scrollOffset = next;
        ++g_version;
    }
}
void scroll_page(Term& t, bool older) { scroll_by(t, older, 0); }
}

void Terminal::ScrollPageUp(uint32_t winId) {
    IrqOff g;
    if (auto* t = get(winId ? ForWindow(winId) : Current())) scroll_page(*t, true);
}

void Terminal::ScrollPageDown(uint32_t winId) {
    IrqOff g;
    if (auto* t = get(winId ? ForWindow(winId) : Current())) scroll_page(*t, false);
}

void Terminal::ScrollLines(uint32_t winId, int32_t lines) {
    if (!lines || !winId) return;
    IrqOff g;
    if (auto* t = get(ForWindow(winId)))
        scroll_by(*t, lines > 0, (uint32_t)(lines > 0 ? lines : -lines));
}

void Terminal::FollowOutput(uint32_t winId) {
    IrqOff g;
    if (auto* t = get(winId ? ForWindow(winId) : Current()); t && t->scrollOffset) {
        t->scrollOffset = 0;
        ++g_version;
    }
}

}} // namespace
