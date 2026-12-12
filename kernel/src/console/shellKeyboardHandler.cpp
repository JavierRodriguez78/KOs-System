#include <console/shell.hpp>
#include <console/threaded_shell.hpp>
#include <console/tty.hpp>
#ifndef KOS_BUILD_APPS
#include <graphics/terminal.hpp>
#include <ui/framework.hpp>
#endif
#include <drivers/keyboard/keyboard.hpp>
#include <lib/stdio.hpp>
#include <kernel/globals.hpp>
#include <console/logger.hpp>


using namespace kos::common;    
using namespace kos::console;


extern "C" void sys_offer_key(int8_t c);


ShellKeyboardHandler::ShellKeyboardHandler(){
};

ShellKeyboardHandler::~ShellKeyboardHandler(){

};


void ShellKeyboardHandler::OnKeyDown(int8_t c){
    #ifndef KOS_BUILD_APPS
    // Graphical desktop: the key belongs to the focused terminal window, to
    // its line editor or, while it runs a command, to that program.
    if (kos::gfx::IsAvailable() && kos::gfx::Terminal::IsActive()) {
        const uint32_t focused = kos::ui::GetFocusedWindow();
        if (kos::gfx::Terminal::ForWindow(focused) != kos::gfx::Terminal::kNone) {
            kos::console::ThreadedShell* sh = kos::console::ThreadedShellAPI::ShellForWindow(focused);
            // PageUp/PageDown scroll the terminal, unless a program is running:
            // then they are its keys (editors, pagers).
            if (!sh || !sh->IsRunningCommand()) {
                if (c == (int8_t)0xF1) { kos::gfx::Terminal::ScrollPageUp(focused); return; }   // PageUp
                if (c == (int8_t)0xF2) { kos::gfx::Terminal::ScrollPageDown(focused); return; } // PageDown
            }
            if (!sh || sh->IsRunningCommand()) sys_offer_key(c);
            if (sh) sh->OnKeyPressed(c);
            return;
        }
        // Another window has the focus: programs polling keys may still read it.
        sys_offer_key(c);
        if (focused == 0 && kos::console::g_threaded_shell)
            kos::console::g_threaded_shell->OnKeyPressed(c);
        return;
    }
    #endif
    // Text mode (or no terminal yet): offer the key to applications, then to the shell.
    sys_offer_key(c);
    bool graphics = false;
    #ifndef KOS_BUILD_APPS
    graphics = kos::gfx::IsAvailable();
    #endif
    bool consumed = graphics ? false : kos::sys::TryDeliverKey(c);
    if (consumed) return;
    if (kos::console::g_threaded_shell) {
        kos::console::g_threaded_shell->OnKeyPressed(c);
    } else if (kos::g_shell) {
        kos::g_shell->InputChar(c);
    }
}
