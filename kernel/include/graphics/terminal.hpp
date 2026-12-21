#ifndef KOS_GRAPHICS_TERMINAL_HPP
#define KOS_GRAPHICS_TERMINAL_HPP

#include <common/types.hpp>
#include <graphics/compositor.hpp>

namespace kos { namespace gfx {

// Graphical terminals that mirror TTY output: one text buffer (characters and
// fg/bg colours, with scrollback) per tab. Not a full emulator.
//
// Several terminals can be open at once. Output goes to the terminal of the
// thread that writes (BindThread: a shell thread and the commands it runs),
// or to an explicit target (Target, e.g. key echo from the keyboard IRQ);
// unbound threads write to the focused terminal, else the first one.
// The static calls below act on that current terminal.
class Terminal {
public:
    static constexpr int32_t kMaxTerminals = 8;
    static constexpr uint32_t kTabsPerWindow = 4;
    static constexpr uint32_t kTabBarHeight = 24;
    static constexpr uint8_t kBodyOpacity = 224;
    static constexpr int32_t kNone = -1;

    // --- instances
    static int32_t Create(uint32_t winId, uint32_t cols = 80, uint32_t rows = 25, bool useTallFont = true);
    static void Destroy(int32_t term);                 // frees it; its threads' output is dropped
    static int32_t ForWindow(uint32_t winId);          // kNone if winId is not a terminal
    static uint32_t WindowOf(int32_t term);
    static bool SelectTab(int32_t term);
    static bool DetachTab(int32_t term);
    // Returns a tab index, or the special values below.
    static int32_t TabAt(uint32_t winId, int x, int y, bool& close);
    static constexpr int32_t kNewTab = -2;
    static constexpr int32_t kTabStrip = -3;
    static int32_t Count();
#ifdef KOS_RING3_PROCESS_TEST
    static bool TestContains(int32_t term, const char* text);
#endif

    // --- output routing
    static void BindThread(uint32_t threadId, int32_t term);
    static int32_t ThreadTerminal(uint32_t threadId);  // kNone if unbound
    static int32_t Current();                          // kNone if output should be dropped
    // Route output of this CPU to term for the scope (interrupts are off meanwhile).
    class Target {
    public:
        explicit Target(int32_t term);
        ~Target();
    private:
        int32_t prev_;
        uint32_t flags_;
    };

    // --- legacy single-terminal API (acts on Current())
    static bool Initialize(uint32_t winId, uint32_t cols = 80, uint32_t rows = 25, bool useTallFont = true);
    static void Shutdown();
    static void PutChar(int8_t c);
    static bool WriteForWindow(int32_t term, uint32_t window, const char* text, uint32_t n);
    static void Write(const int8_t* s);
    static void Clear();
    static bool ClearBound();  // Calling shell only; never falls back to focus.
    static void SetColor(uint8_t fg, uint8_t bg);
    static void RenderWindow(uint32_t winId);          // draw a terminal window's text (each frame)
    static void Render();                              // RenderWindow of the current terminal
    static void SetWindow(uint32_t wid);               // rebind the current terminal's window
    static void SetTallFont(bool enable);              // runtime toggle (8x16 vs 8x8), all terminals
    static bool TallFont();                            // cells are 8x16 (else 8x8)
    // Block characters are drawn as filled quarters of the cell. CP437's
    // full, half blocks (0xDB, 0xDC lower, 0xDF upper, 0xDD left, 0xDE right)
    // and, for the other quarter combinations, bytes that valid UTF-8 never
    // uses (0xF5-0xFE). Quarter bits: 1 top left, 2 top right, 4 bottom left,
    // 8 bottom right. QuarterChar gives the byte of a mask (0: a space).
    static uint8_t QuarterChar(uint8_t mask);
    static bool IsActive();                            // any terminal open
    static uint32_t GetWindowId();                     // window of the current terminal
    static void MoveCursor(uint32_t col, uint32_t row);
    static void GetSize(uint32_t& outCols, uint32_t& outRows);
    // Incremented on every visible change (text, colours, cursor, scroll) so
    // the window manager can skip frames while the terminals are idle.
    static uint32_t ContentVersion();
    // Full-screen programs: replace the current terminal's screen with cells
    // ((attr << 8) | ch), clear the rest and hide the cursor.
    static void Screen(const uint16_t* cells, uint32_t cols, uint32_t rows);
    // Viewport overlay used by the trusted foreground monitor; does not replace scrollback.
    static bool TopPanelSize(int32_t term, uint32_t window, uint32_t& cols, uint32_t& rows);
    static bool ShowTopPanel(int32_t term, uint32_t window, uint32_t owner, const uint16_t* cells);
    static void HideTopPanel(int32_t term, uint32_t window, uint32_t owner);
    // Scrollback of the terminal in window winId (0: the current terminal)
    static void ScrollPageUp(uint32_t winId = 0);
    static void ScrollPageDown(uint32_t winId = 0);
    // Mouse wheel: `lines` > 0 shows older output, < 0 newer
    static void ScrollLines(uint32_t winId, int32_t lines);
    static void FollowOutput(uint32_t winId = 0);
    // Desktop pointer integration. Hover is the topmost unobscured terminal.
    // True while this gesture belongs to the scrollbar, including release.
    static bool UpdateScrollbar(uint32_t hoverWindow, int x, int y, bool left, bool pressed);
    static bool ScrollbarCaptured();
};

}} // namespace

#endif // KOS_GRAPHICS_TERMINAL_HPP
