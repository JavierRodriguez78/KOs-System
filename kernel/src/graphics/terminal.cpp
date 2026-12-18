#include <graphics/terminal.hpp>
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
    uint32_t windowId;
    Cell* buffer;
    uint32_t cols, rows;
    uint32_t capacityRows;   // stored rows (scrollback)
    uint32_t cursorCol, cursorRow;
    uint8_t fg, bg;
    uint32_t scrollOffset;   // rows scrolled back from the cursor-following view
};

Term g_terms[Terminal::kMaxTerminals];
volatile uint32_t g_version = 0;
bool g_tallFont = true;
int32_t g_override = Terminal::kNone;   // Target scope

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

void clear_term(Term& t) {
    const uint32_t count = t.cols * t.capacityRows;
    for (uint32_t i = 0; i < count; ++i) { t.buffer[i].ch = ' '; t.buffer[i].fg = t.fg; t.buffer[i].bg = t.bg; }
    t.cursorCol = 0; t.cursorRow = 0; t.scrollOffset = 0;
}

void scroll_if_needed(Term& t) {
    if (t.cursorRow < t.capacityRows) return;
    // Keep appending on the last row: shift everything up one row.
    t.cursorRow = t.capacityRows - 1;
    for (uint32_t r = 1; r < t.capacityRows; ++r) {
        Cell* dst = &t.buffer[(r - 1) * t.cols];
        Cell* src = &t.buffer[r * t.cols];
        for (uint32_t c = 0; c < t.cols; ++c) dst[c] = src[c];
    }
    Cell* last = &t.buffer[(t.capacityRows - 1) * t.cols];
    for (uint32_t c = 0; c < t.cols; ++c) { last[c].ch = ' '; last[c].fg = t.fg; last[c].bg = t.bg; }
}

void put_char(Term& t, int8_t ch) {
    t.scrollOffset = 0; // new output snaps the view back to the cursor
    if (ch == '\n') { t.cursorCol = 0; ++t.cursorRow; scroll_if_needed(t); return; }
    if (ch == '\r') { t.cursorCol = 0; return; }
    if (ch == '\t') { for (int i = 0; i < 4; ++i) put_char(t, ' '); return; }
    if (ch == '\b') { if (t.cursorCol > 0) --t.cursorCol; return; }
    if (t.cursorRow >= t.capacityRows) scroll_if_needed(t);
    const uint32_t idx = t.cursorRow * t.cols + t.cursorCol;
    if (idx < t.cols * t.capacityRows) {
        t.buffer[idx].ch = (char)ch; t.buffer[idx].fg = t.fg; t.buffer[idx].bg = t.bg;
    }
    ++t.cursorCol;
    if (t.cursorCol >= t.cols) { t.cursorCol = 0; ++t.cursorRow; }
    scroll_if_needed(t);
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
        g_terms[slot].used = true;          // reserve
        g_terms[slot].windowId = 0;
    }
    Term& t = g_terms[slot];
    t.cols = cols; t.rows = rows;
    t.capacityRows = layout.capacityRows;
    t.fg = 7; t.bg = 0;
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
        t->used = false; t->windowId = 0; t->buffer = nullptr;
        for (uint32_t i = 0; i < kMaxBindings; ++i)
            if (g_bind[i].tid && g_bind[i].term == term) g_bind[i].dead = true;
        ++g_version;
    }
    if (buf) Heap::Free(buf);
}

int32_t Terminal::ForWindow(uint32_t winId) {
    if (!winId) return kNone;
    for (int32_t i = 0; i < kMaxTerminals; ++i)
        if (g_terms[i].used && g_terms[i].windowId == winId) return i;
    return kNone;
}

uint32_t Terminal::WindowOf(int32_t term) {
    Term* t = get(term);
    return t ? t->windowId : 0;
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
    for (uint32_t i = 0; i < kMaxBindings; ++i)
        if (g_bind[i].tid == threadId) { g_bind[i].term = term; g_bind[i].dead = false; return; }
    Binding& b = g_bind[g_bind_next];
    g_bind_next = (g_bind_next + 1) % kMaxBindings;
    b.tid = threadId; b.term = term; b.dead = false;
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

void Terminal::Clear() {
    IrqOff g;
    ++g_version;
    Term* t = get(Current());
    if (t) clear_term(*t);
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
    t->scrollOffset = 0;
    t->cursorRow = 0;
    t->cursorCol = t->cols;      // off screen: no cursor block
}

void Terminal::Render() { RenderWindow(GetWindowId()); }

void Terminal::RenderWindow(uint32_t winId) {
    Term* tp = get(ForWindow(winId));
    if (!tp || !tp->buffer) return;
    const Term& t = *tp;
    kos::gfx::WindowDesc desc; if (!kos::ui::GetWindowDesc(winId, desc)) return;
    // Client area (below the ~18 px title bar)
    uint32_t clientX = desc.x;
    uint32_t clientY = desc.y + 18;
    uint32_t clientW = desc.w;
    uint32_t clientH = (desc.h > 18) ? (desc.h - 18) : 0;
    if (clientH == 0) return;
    const uint32_t cw = 8; const uint32_t ch = g_tallFont ? 16u : 8u;
    uint32_t maxRows = clientH / ch;
    uint32_t maxCols = clientW / cw;
    if (maxRows == 0 || maxCols == 0) return;
    uint32_t visibleRows = (t.rows < maxRows ? t.rows : maxRows);
    if (visibleRows > t.capacityRows) visibleRows = t.capacityRows;
    // Follow the cursor; scrollOffset is how many rows the user scrolled back.
    uint32_t followStart = (t.cursorRow + 1 > visibleRows) ? (t.cursorRow + 1 - visibleRows) : 0;
    uint32_t back = (t.scrollOffset < followStart) ? t.scrollOffset : followStart;
    uint32_t startRow = followStart - back;
    uint32_t cols = (t.cols < maxCols ? t.cols : maxCols);
    for (uint32_t r = 0; r < visibleRows; ++r) {
        uint32_t bufferRow = startRow + r;
        for (uint32_t c = 0; c < cols; ++c) {
            const Cell& cell = t.buffer[bufferRow * t.cols + c];
            uint32_t fgRGB = vgaColorToRGB(cell.fg);
            uint32_t bgRGB = vgaColorToRGB(cell.bg);
            char chv = cell.ch;
            if (chv < 32 || chv > 127) chv = '?';
            const uint8_t* glyph8 = kFont8x8Basic[chv - 32];
            uint32_t gx = clientX + c * cw;
            uint32_t gy = clientY + r * ch;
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
    // Cursor: inverse block, only in the focused terminal
    if (kos::ui::GetFocusedWindow() != winId) return;
    if (t.cursorRow >= startRow && t.cursorRow < startRow + visibleRows && t.cursorCol < cols) {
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
}

void Terminal::ScrollPageUp(uint32_t winId) {
    IrqOff g;
    ++g_version;
    Term* t = get(winId ? ForWindow(winId) : Current());
    if (!t) return;
    uint32_t maxBack = (t->cursorRow + 1 > t->rows) ? (t->cursorRow + 1 - t->rows) : 0;
    t->scrollOffset += t->rows;
    if (t->scrollOffset > maxBack) t->scrollOffset = maxBack;
}

void Terminal::ScrollPageDown(uint32_t winId) {
    IrqOff g;
    ++g_version;
    Term* t = get(winId ? ForWindow(winId) : Current());
    if (!t) return;
    t->scrollOffset = (t->scrollOffset > t->rows) ? (t->scrollOffset - t->rows) : 0;
}

}} // namespace
