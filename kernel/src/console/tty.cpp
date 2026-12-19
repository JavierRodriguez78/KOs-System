#include <console/tty.hpp>
#include <drivers/vga/vga.hpp>
#ifndef KOS_BUILD_APPS
#include <graphics/terminal.hpp>
#include <process/scheduler.hpp>
#endif

using namespace kos::common;
using namespace kos::console;
using namespace kos::drivers::vga;

    
    VGA TTY::vga;

#ifndef KOS_BUILD_APPS
// Pre-initialization buffer to capture shell output before graphical terminal exists
static char g_preterm_buffer[4096];
static uint32_t g_preterm_len = 0;
static bool g_preterm_flushed = false;

static void preterm_store(const int8_t* s) {
    if (g_preterm_flushed) return;
    if (!s) return;
    while (*s && g_preterm_len < sizeof(g_preterm_buffer)-1) {
        g_preterm_buffer[g_preterm_len++] = (char)*s++;
    }
    g_preterm_buffer[g_preterm_len] = 0;
}

static void preterm_store_char(int8_t c) {
    if (g_preterm_flushed) return;
    if (g_preterm_len < sizeof(g_preterm_buffer)-1) {
        g_preterm_buffer[g_preterm_len++] = (char)c;
        g_preterm_buffer[g_preterm_len] = 0;
    }
}

static void preterm_try_flush() {
    if (g_preterm_flushed) return;
    if (!kos::gfx::Terminal::IsActive()) return;
    if (g_preterm_len) {
        kos::gfx::Terminal::Write((const int8_t*)g_preterm_buffer);
    }
    g_preterm_flushed = true; // discard subsequent buffering
}
#endif

    // Output capture belongs to one thread: the others keep writing to the
    // screen (a build in the background must not swallow a terminal's output).
    static int8_t* s_cap_buf = nullptr;
    static uint32_t s_cap_size = 0;
    static uint32_t s_cap_len = 0;
    static uint32_t s_cap_thread = 0;

    static inline uint32_t current_thread_id() {
    #ifndef KOS_BUILD_APPS
        auto* sch = kos::process::g_scheduler;
        auto* t = sch ? sch->GetCurrentTask() : nullptr;
        return t ? t->task_id : 0;
    #else
        return 0;
    #endif
    }

    static inline bool capturing() {
        return s_cap_buf && current_thread_id() == s_cap_thread;
    }

    static inline void cap_put(int8_t c) {
        if (s_cap_len + 1 < s_cap_size) { s_cap_buf[s_cap_len++] = c; s_cap_buf[s_cap_len] = 0; }
    }

    void TTY::BeginCapture(int8_t* buf, uint32_t size) {
        s_cap_len = 0;
        s_cap_size = (buf && size) ? size : 0;
        s_cap_thread = current_thread_id();
        s_cap_buf = s_cap_size ? buf : nullptr;
        if (s_cap_buf) s_cap_buf[0] = 0;
    }

    uint32_t TTY::EndCapture() {
        const uint32_t n = s_cap_len;
        s_cap_buf = nullptr; s_cap_size = 0; s_cap_len = 0;
        return n;
    }

    void TTY::Clear(){
        if (capturing()) return;
        vga.Clear();
        #ifndef KOS_BUILD_APPS
        preterm_store((const int8_t*)"\f"); // marker
        kos::gfx::Terminal::Clear();
        #endif
    }

    void TTY::ClearShell() {
        if (capturing()) return;
#ifndef KOS_BUILD_APPS
        if (kos::gfx::Terminal::ClearBound()) return;
        // An unbound or closed graphical shell must not fall through to
        // whichever window happens to have focus.
        if (kos::gfx::IsAvailable() && kos::gfx::Terminal::IsActive()) return;
#endif
        vga.Clear();
    }

    void TTY::ScrollText(bool older) { vga.ScrollBack(older); }
    void TTY::FollowTextOutput() { vga.FollowOutput(); }

    void TTY::PutChar(int8_t c){
        if (capturing()) { cap_put(c); return; }
        vga.PutChar(c);
        #ifndef KOS_BUILD_APPS
        if (kos::gfx::Terminal::IsActive()) {
            preterm_try_flush();
            kos::gfx::Terminal::PutChar(c);
        } else {
            preterm_store_char(c);
        }
        #endif
    }

    void TTY::Write(const int8_t* str){
        if (capturing()) { while (str && *str) cap_put(*str++); return; }
        vga.Write(str);
        #ifndef KOS_BUILD_APPS
        if (kos::gfx::Terminal::IsActive()) {
            preterm_try_flush();
            kos::gfx::Terminal::Write(str);
        } else {
            preterm_store(str);
        }
        #endif
    }

    void TTY::WriteHex(uint8_t key){
        // Hex output converts to two characters; we mimic with simple hex digits
        const char* hex = "0123456789ABCDEF";
        char buf[3]; buf[0] = hex[(key >> 4) & 0xF]; buf[1] = hex[key & 0xF]; buf[2] = 0;
        if (capturing()) { cap_put(buf[0]); cap_put(buf[1]); return; }
        vga.WriteHex(key);
        #ifndef KOS_BUILD_APPS
        if (kos::gfx::Terminal::IsActive()) {
            preterm_try_flush();
            kos::gfx::Terminal::Write((const int8_t*)buf);
        } else {
            preterm_store((const int8_t*)buf);
        }
        #endif
    }

    void TTY::SetColor(uint8_t fg, uint8_t bg){
        if (capturing()) return;
        vga.SetColor(fg, bg);
        #ifndef KOS_BUILD_APPS
        if (kos::gfx::Terminal::IsActive()) {
            kos::gfx::Terminal::SetColor(fg, bg);
        }
        #endif
    }

    void TTY::SetAttr(uint8_t a){
        if (capturing()) return;
        vga.SetAttr(a);
        // Propagate attribute to graphical terminal when active
        // VGA text mode attribute format: [BG(3):I][FG(3):I]
        #ifndef KOS_BUILD_APPS
        if (kos::gfx::Terminal::IsActive()) {
            uint8_t fg = (a & 0x0F);
            uint8_t bg = ((a >> 4) & 0x0F);
            kos::gfx::Terminal::SetColor(fg, bg);
        }
        #endif
    }

    void TTY::MoveCursor(uint32_t col, uint32_t row) {
        vga.SetCursor((uint8_t)col, (uint8_t)row);
        #ifndef KOS_BUILD_APPS
        if (kos::gfx::Terminal::IsActive()) {
            kos::gfx::Terminal::MoveCursor(col, row);
        }
        #endif
    }

#ifndef KOS_BUILD_APPS
    void TTY::DiscardPreinitBuffer() {
        // Permanently drop any captured boot output so GUI terminal starts clean
        g_preterm_len = 0;
        g_preterm_buffer[0] = 0;
        g_preterm_flushed = true; // mark as flushed so it won't be printed later
    }
#else
    void TTY::DiscardPreinitBuffer() { /* no-op in apps build */ }
#endif