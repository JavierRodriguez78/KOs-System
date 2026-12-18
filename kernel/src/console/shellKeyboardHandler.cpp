#include <console/shell.hpp>
#include <console/threaded_shell.hpp>
#include <console/tty.hpp>
#ifndef KOS_BUILD_APPS
#include <graphics/terminal.hpp>
#include <ui/framework.hpp>
#include <ui/app_gfx.hpp>
#include <ui/input.hpp>
#include <process/scheduler.hpp>
#endif
#include <drivers/keyboard/keyboard.hpp>
#include <lib/stdio.hpp>
#include <kernel/globals.hpp>
#include <console/logger.hpp>


using namespace kos::common;    
using namespace kos::console;


extern "C" void sys_offer_key(int8_t c);
extern "C" void sys_offer_key_to_terminal(int32_t term, int8_t c);


ShellKeyboardHandler::ShellKeyboardHandler(){
};

ShellKeyboardHandler::~ShellKeyboardHandler(){

};


void ShellKeyboardHandler::OnKeyDown(int8_t c){
    #ifndef KOS_BUILD_APPS
    if (kos::ui::DesktopMenuActive()) return;
    // Graphical desktop: the key belongs to the focused terminal window, to
    // its line editor or, while it runs a command, to that program.
    if (kos::gfx::IsAvailable() && kos::gfx::Terminal::IsActive()) {
        const uint32_t focused = kos::ui::GetFocusedWindow();
        const int32_t term = kos::gfx::Terminal::ForWindow(focused);
        if (term != kos::gfx::Terminal::kNone) {
            kos::console::ThreadedShell* sh = kos::console::ThreadedShellAPI::ShellForWindow(focused);
            // PageUp/PageDown scroll the terminal, unless a program is running:
            // then they are its keys (editors, pagers).
            if (!sh || !sh->IsRunningCommand()) {
                if (c == (int8_t)0xF1) { kos::gfx::Terminal::ScrollPageUp(focused); return; }   // PageUp
                if (c == (int8_t)0xF2) { kos::gfx::Terminal::ScrollPageDown(focused); return; } // PageDown
                kos::gfx::Terminal::FollowOutput(focused);
            }
            // Each terminal has its own queue: programs in other terminals
            // never see these keys.
            if (sh && sh->IsRunningCommand() && kos::process::g_scheduler &&
                kos::process::g_scheduler->RouteUserKey(term, focused, uint8_t(c))) return;
            if (!sh || sh->IsRunningCommand()) sys_offer_key_to_terminal(term, c);
            if (sh) sh->OnKeyPressed(c);
            return;
        }
        // A program's own window gets its keys through kos_gfx_next_event only.
        if (focused && kos::ui::appgfx::IsAppWindow(focused)) return;
        // Another window has the focus: programs polling keys may still read it.
        sys_offer_key(c);
        if (focused == 0 && kos::console::g_threaded_shell)
            kos::console::g_threaded_shell->OnKeyPressed(c);
        return;
    }
    #endif
    // Text mode (or no terminal yet): offer the key to applications, then to the shell.
    bool graphics = false;
    #ifndef KOS_BUILD_APPS
    graphics = kos::gfx::IsAvailable();
    #endif
#ifndef KOS_BUILD_APPS
    if (!graphics && kos::process::g_scheduler &&
        kos::process::g_scheduler->RouteUserKey(-1, 0, uint8_t(c))) return;
#endif
    if (!graphics && kos::g_shell && kos::g_shell->CanScrollOutput()) {
        if (c == (int8_t)0xF1 || c == (int8_t)0xF2) {
            TTY::ScrollText(c == (int8_t)0xF1);
            return;
        }
        // Editing resumes at the live prompt; the history being read is not edited.
        TTY::FollowTextOutput();
    }
    sys_offer_key(c);
    bool consumed = graphics ? false : kos::sys::TryDeliverKey(c);
    if (consumed) return;
    if (kos::console::g_threaded_shell) {
        kos::console::g_threaded_shell->OnKeyPressed(c);
    } else if (kos::g_shell) {
        kos::g_shell->InputChar(c);
    }
}
