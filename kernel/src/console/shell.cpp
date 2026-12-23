#include <console/user_home.hpp>
#include <kernel/power.hpp>
#include <console/protected_text_ide.hpp>
#include <kernel/boot_options.hpp>

#include <console/shell.hpp>
#include <console/runuser.hpp>
#include <console/tty.hpp>
#include <lib/string.hpp>
#include <lib/command_line.hpp>
#ifdef KOS_VFAT_READ_TEST
#include "vfat_shell_probe.hpp"
#endif
#include <drivers/keyboard/keyboard.hpp>
#include <fs/filesystem.hpp>
#include <lib/elfloader.hpp>
// sys API utilities are declared in stdio.hpp
#include <lib/stdio.hpp>
#include <lib/sysapi.hpp>
// Logo printer
#include <console/logo.hpp>
#include <console/logger.hpp>
#include <graphics/framebuffer.hpp>
#include <ui/cursor.hpp>
#include <ui/input.hpp>
#include <ui/logo_window.hpp>
#include <kernel/globals.hpp>
#include <drivers/mouse/mouse_driver.hpp>
// Scheduler / threads
#include <process/scheduler.hpp>
// Pipe management
#include <process/pipe.hpp>
#include <process/message_queue.hpp>
#include <services/user_service.hpp>
#include <services/service_manager.hpp>

using namespace kos::console;
using namespace kos::lib;
using namespace kos::drivers;
using namespace kos::sys;
using namespace kos::process;

// File-local TTY instance for output
static TTY tty;

// Optional filesystem access from shell
namespace kos { 
    namespace fs { 
        class Filesystem; 
    } 
}

// Use fully qualified name for global filesystem pointer

// (logo printer now lives in src/console/logo.cpp)

Shell::Shell() : bufferIndex(0) {
    for (int32_t i = 0; i < BUFFER_SIZE; ++i) buffer[i] = 0;
    mode = Mode::LoginUser;
    loginUserLen = 0;
}

void Shell::PrintPrompt() {
    const auto* usvc = kos::services::GetUserService();
    char display[kos::services::user_home::PathCapacity];
    const int8_t* real = kos::sys::table()->cwd ? kos::sys::table()->cwd : "/";
    const int8_t* cwd = kos::console::user_home::PromptPath(real, usvc, display);
    // Prompt prefix: user@kos:
    const int8_t* uname = usvc ? usvc->CurrentUserName() : (const int8_t*)"user";
    bool isRoot = usvc ? usvc->IsSuperuser() : false;
    tty.Write(uname);
    tty.Write((const int8_t*)"@kos:");

    // Print path with basename colorized (closest VGA color to #27F5E7 is light cyan = 11)
    // Find last '/'
    const int8_t* last_slash = nullptr;
    for (const int8_t* p = cwd; *p; ++p) {
        if (*p == '/') last_slash = p;
    }
    if (!last_slash) {
        // No slash found, colorize entire cwd
        tty.SetColor(11, 0);
        tty.Write(cwd);
        tty.SetAttr(0x07);
    } else {
        // Write prefix up to and including last '/'
        // Compute length from cwd start to last_slash inclusive
        int32_t prefix_len = (int32_t)(last_slash - cwd + 1);
        // Write prefix normally
        for (int32_t i = 0; i < prefix_len; ++i) tty.PutChar(cwd[i]);
        // Write basename in color
        const int8_t* base = last_slash + 1;
        if (*base) {
            tty.SetColor(11, 0);
            tty.Write(base);
            tty.SetAttr(0x07);
        }
    }

    tty.Write(isRoot ? (const int8_t*)"# " : (const int8_t*)"$ ");
}

// The login screen of the text console: the screen is cleared, the small
// logo is centred at the top and the prompt sits below a short heading, so
// on 80 x 25 everything fits with room for a few failed attempts.
void Shell::ShowLoginScreen(const char* notice) {
    tty.SetAttr(0x07);
    tty.Clear();
    tty.PutChar('\n');
    PrintLogoCompact();
    auto centred = [&](const char* text, uint8_t attr) {
        uint32_t len = 0;
        while (text[len]) ++len;
        for (uint32_t i = len < 80 ? (80 - len) / 2 : 0; i > 0; --i) tty.PutChar(' ');
        tty.SetAttr(attr);
        tty.Write(text);
        tty.SetAttr(0x07);
        tty.PutChar('\n');
    };
    tty.PutChar('\n');
    centred("KOs System - text console", 0x0F);
    centred(kos::kernel::LegacyExecutionEnabled()
                ? "LEGACY mode: only run trusted software (Ring 0)"
                : "Sign in to continue", 0x08);
    tty.PutChar('\n');
    if (notice) {
        tty.Write(notice);
        tty.PutChar('\n');
    }
    tty.Write("KOS login: ");
}

void Shell::Run() {
    // From the login prompt on, kernel messages go to the serial line and
    // the journal only: written here they would land in the middle of the
    // prompt and of what is typed.
    Logger::MuteTTY(true);
    // Initialize built-in command registry so core commands are available
    kos::console::CommandRegistry::Init();
    // Interactive login prompt before normal shell
    ShowLoginScreen();
    // Initialize current working directory to filesystem root
    // Regardless of filesystem presence, use "/" as the starting directory
    SetCwd((const int8_t*)"/");
    // Welcome will be printed after successful login
    // Keys arrive through InputChar() from the keyboard interrupt. Commands
    // are run here, in this thread, with interrupts enabled: a program can
    // sleep, be preempted and read further keys (top, ping, ...).
#ifdef KOS_VFAT_READ_TEST
    bool tested = false;
#endif
    while (true) {
#ifdef KOS_VFAT_READ_TEST
        if (!tested && mode == Mode::Normal) {
            tested = true;
            RunVfatShellProbe("vfat-shell-text", [&](const char* line) { ExecuteCommand(line); });
        }
#endif
        if (pending) {
            running = true;
            pending = false;
            ExecuteCommand(pendingLine);
            running = false;
            if (mode == Mode::Normal) PrintPrompt();
        }
        SchedulerAPI::SleepThread(10);
    }
}

void Shell::InputChar(int8_t c) {
    // Normalize CR to LF and handle Enter immediately
    if (c == '\r') c = '\n';
    // While a command runs, its keys belong to it (it reads them with kos_key_poll).
    if (pending || running) return;
    // Handle login modes separately
    if (mode != Mode::Normal) {
        // Enforce timeout lock if set
        uint32_t now = kos::services::ServiceManager::UptimeMs();
        if (lock_until_ms != 0 && now != 0 && now < lock_until_ms) {
            return; // ignore input until timeout elapses
        }
        lock_until_ms = 0;
        if (mode == Mode::LoginUser) {
            if (c == '\n') {
                loginUser[loginUserLen] = 0;
                tty.Write("\nPassword: ");
                mode = Mode::LoginPass;
                bufferIndex = 0;
                return;
            } else if (c == '\b' || c == 127) {
                if (loginUserLen > 0) { loginUserLen--; tty.Write("\b \b"); }
                return;
            } else if (c >= 32 && loginUserLen < (int)sizeof(loginUser)-1) {
                loginUser[loginUserLen++] = c;
                tty.PutChar(c);
                return;
            } else {
                return;
            }
        } else if (mode == Mode::LoginPass) {
            if (c == '\n') {
                buffer[bufferIndex] = 0;
                auto* usvc = kos::services::GetUserService();
                bool ok = (usvc && usvc->Login(loginUser, buffer));
                // Wipe the password: the same buffer holds the next command line.
                for (int32_t i = 0; i < BUFFER_SIZE; ++i) buffer[i] = 0;
                bufferIndex = 0;
                tty.Write("\n");
                if (ok) {
                    tty.Write("Welcome to KOS Shell\n");
                    tty.Write(kos::kernel::LegacyExecutionEnabled()
                        ? "LEGACY: only run trusted software (Ring 0)\n"
                        : "PROTECTED: external programs run in Ring 3\n");
                    mode = Mode::Normal;
                    PrintPrompt();
                } else {
                    tty.Write("Login incorrect\n");
                    // Reset and prompt again
                    loginUserLen = 0;
                    bufferIndex = 0;
                    if (--retries_left <= 0) {
                        uint32_t now2 = kos::services::ServiceManager::UptimeMs();
                        lock_until_ms = (now2 ? now2 : 0) + 3000; // 3s lock
                        retries_left = 3;
                        tty.Write("Too many attempts. Try again in 3s.\n");
                    }
                    mode = Mode::LoginUser;
                    tty.Write("KOS login: ");
                }
                return;
            } else if (c == '\b' || c == 127) {
                if (bufferIndex > 0) { bufferIndex--; tty.Write("\b \b"); }
                return;
            } else if (c >= 32 && bufferIndex < BUFFER_SIZE - 1) {
                // mask password input
                buffer[bufferIndex++] = c;
                tty.PutChar('*');
                return;
            } else {
                return;
            }
        }
    }
    if (c == '\n') {
        tty.PutChar('\n');
        if (lineOverflow) {
            lineOverflow = false;
            bufferIndex = 0;
            tty.Write(command_line::Message(command_line::TooLong));
            PrintPrompt();
            return;
        }
        buffer[bufferIndex] = 0;
        if (bufferIndex == 0) { history.StopBrowsing(); PrintPrompt(); return; }
        history.Add((const char*)buffer);
        for (int32_t i = 0; i <= bufferIndex; ++i) pendingLine[i] = buffer[i];
        bufferIndex = 0;
        pending = true;                       // Run() executes it and prints the prompt
        return;
    } else if (c == '\b' || c == 127) { // Backspace
        history.StopBrowsing();
        if (bufferIndex > 0) {
            bufferIndex--;
            tty.Write("\b \b");
        }
        return;
    } else if (c == (int8_t)0xF3 || c == (int8_t)0xF4) {   // Up, Down: the lines run before
        buffer[bufferIndex] = 0;
        const char* line = c == (int8_t)0xF3 ? history.Older((const char*)buffer) : history.Newer();
        if (line) ReplaceLine(line);
        return;
    } else if (uint8_t(c) >= 0xE1) {    // other special keys (F1..F12, arrows...): nothing to type
        return;
    }

    // Handle control characters (Ctrl+[A-Z] -> 1..26). Other controls ignored.
    if (c > 0 && c < 32) {
        switch (c) {
            case 3: // Ctrl+C: cancel current line
                history.StopBrowsing();
                tty.Write("^C\n");
                bufferIndex = 0;
                lineOverflow = false;
                PrintPrompt();
                return;
            case 12: // Ctrl+L: clear screen
                tty.Clear();
                PrintPrompt();
                return;
            case 21: // Ctrl+U: kill line
                history.StopBrowsing();
                lineOverflow = false;
                while (bufferIndex > 0) {
                    bufferIndex--;
                    tty.Write("\b \b");
                }
                return;
            default:
                // Ignore other control chars in shell (do not echo)
                return;
        }
    } else if (!lineOverflow && uint8_t(c) >= 32) {
        history.StopBrowsing();
        if (bufferIndex == BUFFER_SIZE - 1) { lineOverflow = true; return; }
        buffer[bufferIndex++] = c;
        tty.PutChar(c);
    }
}

void Shell::ReplaceLine(const char* line) {
    while (bufferIndex > 0) { bufferIndex--; tty.Write("\b \b"); }
    lineOverflow = false;
    while (line[bufferIndex] && bufferIndex < BUFFER_SIZE - 1) {
        buffer[bufferIndex] = (int8_t)line[bufferIndex];
        ++bufferIndex;
    }
    buffer[bufferIndex] = 0;
    tty.Write(buffer);
}

void Shell::ExecuteCommand() {
    if (bufferIndex == 0) return;
    ExecuteCommand(buffer);
}

void Shell::ExecuteCommand(const int8_t* command) {
    if (command == nullptr) return;
    if (*command == 0) return;

    int8_t words[command_line::Capacity];
    const int8_t* argv[command_line::MaxArgs];
    const int32_t argc = command_line::Parse(command, words, argv);
    if (argc < 0) { tty.Write(command_line::Message(argc)); return; }
    if (!argc || !argv[0][0]) return;
    const int8_t* prog = argv[0];
    if (String::strcmp(prog, "runuser", 7) == 0 && prog[7] == 0) {
        RunUserHello((uint32_t)argc, argv);
        return;
    }
    if (kos::lib::String::strcmp(prog, "cd") == 0) {
        if (argc > 2) tty.Write("Usage: cd [directory]\n");
        else if (kos::console::user_home::ChangeDirectory(argc == 2 ? argv[1] : "/") != 0)
            tty.Write("cd: directory not available\n");
        return;
    }
    if (kos::kernel::power::HandleConsole(argc, argv)) return;
    if (kos::console::RunProtectedTextIde(argc, argv)) return;

    // Try built-in registry commands first
    if (auto* entry = kos::console::CommandRegistry::Find(prog)) {
        kos::sys::SetArgs(argc, argv, command);
        entry();
        return;
    }

    // Built-in: show logo (text mode)
    if (String::strcmp(prog, (const int8_t*)"logo", 4) == 0 &&
        (prog[4] == 0)) {
        tty.Write("\n");
        PrintLogoBlockArt();
        tty.Write("\n");
        return;
    }

    // Built-in: show logo on framebuffer (32bpp)
    if (String::strcmp(prog, (const int8_t*)"logo32", 6) == 0 &&
        (prog[6] == 0)) {
        // A window on the desktop; else straight to the framebuffer, or
        // blocks in text mode (PrintLogoFramebuffer32 decides)
        if (!kos::ui::logowin::Open()) PrintLogoFramebuffer32();
        return;
    }

    // Built-in: gfxinfo (print framebuffer information)
    if (String::strcmp(prog, (const int8_t*)"gfxinfo", 7) == 0 &&
        (prog[7] == 0)) {
        if (gfx::IsAvailable()) {
            const auto& fb = gfx::GetInfo();
            tty.Write("Framebuffer: ");
            tty.Write("addr=0x");
            // Print high then low for 64-bit addr readability (simple hex pairs)
            uint64_t a = fb.addr;
            for (int i = 7; i >= 0; --i) {
                uint8_t byte = (a >> (i*8)) & 0xFF;
                tty.WriteHex(byte);
            }
            tty.Write(" pitch=");
            tty.WriteHex((fb.pitch >> 8) & 0xFF); tty.WriteHex(fb.pitch & 0xFF);
            tty.Write(" size=");
            tty.WriteHex((fb.width >> 8) & 0xFF); tty.WriteHex(fb.width & 0xFF);
            tty.Write("x");
            tty.WriteHex((fb.height >> 8) & 0xFF); tty.WriteHex(fb.height & 0xFF);
            tty.Write("x");
            tty.WriteHex(fb.bpp);
            tty.Write(" type=");
            tty.WriteHex(fb.type);
            tty.Write("\n");
        } else {
            tty.Write("Framebuffer not available. Reboot using the 'graphic mode' GRUB entry.\n");
        }
        return;
    }

    // Built-in: gfxinit (clear framebuffer, draw logo) and optional gfxclear <RRGGBB>
    if (String::strcmp(prog, (const int8_t*)"gfxinit", 7) == 0 && (prog[7] == 0)) {
        if (!gfx::IsAvailable()) {
            tty.Write("Framebuffer not available. Reboot using the 'graphic mode' GRUB entry.\n");
            return;
        }
        // Clear to black and draw logo
        gfx::Clear32(0xFF000000u);
        PrintLogoFramebuffer32();
        tty.Write("Graphics initialized.\n");
        return;
    }

    // Built-in: cursor [crosshair|triangle] (query or set cursor style)
    if (String::strcmp(prog, (const int8_t*)"cursor", 6) == 0 && (prog[6] == 0)) {
        if (!gfx::IsAvailable()) {
            tty.Write("Graphics mode not active; no cursor.\n");
            return;
        }
        if (argc == 1) {
            kos::ui::CursorStyle cs = kos::ui::GetCursorStyle();
            tty.Write("Cursor style: ");
            if (cs == kos::ui::CursorStyle::Crosshair) tty.Write("crosshair\n"); else tty.Write("triangle\n");
            return;
        }
        const int8_t* arg = argv[1];
        if (String::strcmp(arg, (const int8_t*)"crosshair", 9) == 0 && arg[9] == 0) {
            kos::ui::SetCursorStyle(kos::ui::CursorStyle::Crosshair);
            tty.Write("Cursor style set to crosshair\n");
            return;
        } else if (String::strcmp(arg, (const int8_t*)"triangle", 8) == 0 && arg[8] == 0) {
            kos::ui::SetCursorStyle(kos::ui::CursorStyle::Triangle);
            tty.Write("Cursor style set to triangle\n");
            return;
        } else {
            tty.Write("Usage: cursor [crosshair|triangle]\n");
            return;
        }
    }

    // Built-in: mousedbg [on|off] - dump raw mouse bytes (limited)
    if (String::strcmp(prog, (const int8_t*)"mousedbg", 8) == 0 && (prog[8] == 0)) {
        if (argc == 1) {
            tty.Write("Usage: mousedbg [on|off]\n");
            return;
        }
        // Use kernel global pointer (namespace ::kos)
        if (!::kos::g_mouse_driver_ptr) { tty.Write("Mouse driver not initialized\n"); return; }
        const int8_t* arg = argv[1];
        if (String::strcmp(arg, (const int8_t*)"on", 2) == 0 && arg[2] == 0) {
            ::kos::g_mouse_driver_ptr->EnableDebugDump(true);
            tty.Write("Mouse debug dump enabled (prints ~96 bytes)\n");
        } else if (String::strcmp(arg, (const int8_t*)"off", 3) == 0 && arg[3] == 0) {
            ::kos::g_mouse_driver_ptr->EnableDebugDump(false);
            tty.Write("Mouse debug dump disabled\n");
        } else {
            tty.Write("Usage: mousedbg [on|off]\n");
        }
        return;
    }

    if (String::strcmp(prog, (const int8_t*)"gfxclear", 8) == 0 && (prog[8] == 0)) {
        if (!gfx::IsAvailable()) {
            tty.Write("Framebuffer not available.\n");
            return;
        }
        // Optional argument: RRGGBB (hex)
        uint32_t rgba = 0xFF000000u; // default black
        if (argc >= 2) {
            const int8_t* s = argv[1];
            // Skip leading 0x if present
            if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
            uint32_t val = 0;
            for (int i = 0; s[i]; ++i) {
                int8_t ch = s[i];
                uint8_t v;
                if (ch >= '0' && ch <= '9') v = ch - '0';
                else if (ch >= 'a' && ch <= 'f') v = 10 + (ch - 'a');
                else if (ch >= 'A' && ch <= 'F') v = 10 + (ch - 'A');
                else break;
                val = (val << 4) | v;
            }
            // Interpret as RRGGBB
            if (val <= 0xFFFFFFu) rgba = 0xFF000000u | val;
        }
        gfx::Clear32(rgba);
        tty.Write("Framebuffer cleared.\n");
        return;
    }

    // Built-in: mousespace [desktop_w desktop_h]
    if (String::strcmp(prog, (const int8_t*)"mousespace", 10) == 0 && (prog[10] == 0)) {
        if (!kos::gfx::IsAvailable()) {
            tty.Write("Graphics mode not active\n");
            return;
        }

        if (argc == 1) {
            int w = 0, h = 0;
            kos::ui::GetMouseDesktopSpace(w, h);
            tty.Write("Mouse desktop space: ");
            tty.WriteHex((uint32_t)w);
            tty.Write("x");
            tty.WriteHex((uint32_t)h);
            tty.Write(" (hex)\n");
            tty.Write("Usage: mousespace <desktop_w> <desktop_h>\n");
            tty.Write("       mousespace auto\n");
            return;
        }

        if (argc == 2 && String::strcmp(argv[1], (const int8_t*)"auto", 4) == 0 && argv[1][4] == 0) {
            kos::ui::AutoCalibrateMouseDesktopSpace();
            bool saved = kos::ui::SaveMouseDesktopSpaceConfig();
            tty.Write(saved ? "Mouse desktop space auto-calibrated and saved\n"
                            : "Mouse desktop space auto-calibrated (save failed)\n");
            return;
        }

        if (argc < 3) {
            tty.Write("Usage: mousespace <desktop_w> <desktop_h>\n");
            tty.Write("       mousespace auto\n");
            return;
        }

        uint32_t w = 0;
        uint32_t h = 0;
        for (int i = 0; argv[1][i]; ++i) {
            if (argv[1][i] < '0' || argv[1][i] > '9') break;
            w = w * 10u + (uint32_t)(argv[1][i] - '0');
        }
        for (int i = 0; argv[2][i]; ++i) {
            if (argv[2][i] < '0' || argv[2][i] > '9') break;
            h = h * 10u + (uint32_t)(argv[2][i] - '0');
        }

        if (w == 0 || h == 0) {
            tty.Write("Invalid dimensions\n");
            return;
        }

        kos::ui::SetMouseDesktopSpace((int)w, (int)h);
        bool saved = kos::ui::SaveMouseDesktopSpaceConfig();
        tty.Write(saved ? "Mouse desktop space updated and saved\n"
                        : "Mouse desktop space updated (save failed)\n");
        return;
    }



    // Built-in: show scheduler statistics
    if (String::strcmp(prog, (const int8_t*)"ps", 2) == 0 &&
        (prog[2] == 0)) {
        if (!g_scheduler) {
            tty.Write("Scheduler not initialized\n");
        } else {
            tty.Write("Scheduler Statistics:\n");
            tty.Write("  Current task ID: ");
            tty.WriteHex(SchedulerAPI::GetCurrentThreadId());
            tty.Write("\n");

            tty.Write("  Total tasks: ");
            tty.WriteHex(g_scheduler->GetTaskCount());
            tty.Write("\n");

            tty.Write("  Scheduling enabled: ");
            tty.Write(g_scheduler->IsSchedulingEnabled() ? "Yes" : "No");
            tty.Write("\n");
        }
        return;
    }

    // Built-in: whoami
    if (String::strcmp(prog, (const int8_t*)"whoami", 6) == 0 && (prog[6] == 0)) {
        const auto* usvc = kos::services::GetUserService();
        const int8_t* uname = usvc ? usvc->CurrentUserName() : (const int8_t*)"(none)";
        tty.Write(uname);
        tty.PutChar('\n');
        return;
    }

    // Built-in: su <user> <password>
    if (String::strcmp(prog, (const int8_t*)"su", 2) == 0 && (prog[2] == 0)) {
        if (argc < 3) { tty.Write("Usage: su <user> <password>\n"); return; }
        auto* usvc = kos::services::GetUserService();
        if (!usvc) { tty.Write("UserService not available\n"); return; }
        if (usvc->Login(argv[1], argv[2])) {
            tty.Write("Login successful\n");
        } else {
            tty.Write("Authentication failed\n");
        }
        return;
    }

    // Built-in: adduser <user> <password> (root only)
    if (String::strcmp(prog, (const int8_t*)"adduser", 7) == 0 && (prog[7] == 0)) {
        auto* usvc = kos::services::GetUserService();
        if (!usvc) { tty.Write("UserService not available\n"); return; }
        if (!usvc->IsSuperuser()) { tty.Write("adduser: permission denied\n"); return; }
        if (argc < 3) { tty.Write("Usage: adduser <user> <password>\n"); return; }
        if (usvc->AddUser(argv[1], argv[2], false)) tty.Write("User added\n"); else tty.Write("Failed to add user\n");
        return;
    }

    // Built-in: passwd <user> <newpass> (root or self)
    if (String::strcmp(prog, (const int8_t*)"passwd", 6) == 0 && (prog[6] == 0)) {
        auto* usvc = kos::services::GetUserService();
        if (!usvc) { tty.Write("UserService not available\n"); return; }
        if (argc < 3) { tty.Write("Usage: passwd <user> <newpass>\n"); return; }
        const int8_t* target = argv[1];
        const int8_t* curr = usvc->CurrentUserName();
        bool allowed = usvc->IsSuperuser() || (String::strcmp(target, curr) == 0);
        if (!allowed) { tty.Write("passwd: permission denied\n"); return; }
        if (usvc->SetPassword(target, argv[2])) tty.Write("Password updated\n"); else tty.Write("Failed to update password\n");
        return;
    }

    // Built-in: logout - return to login prompt
    if (String::strcmp(prog, (const int8_t*)"logout", 6) == 0 && (prog[6] == 0)) {
        auto* usvc = kos::services::GetUserService();
        if (usvc) usvc->Logout();
        // reset shell to login mode
        mode = Mode::LoginUser;
        loginUserLen = 0;
        bufferIndex = 0;
        retries_left = 3;
        lock_until_ms = 0;
        ShowLoginScreen("Logged out.");
        return;
    }

    // Built-in: detailed thread list
    if (String::strcmp(prog, (const int8_t*)"threads", 7) == 0 &&
        (prog[7] == 0)) {
        if (g_scheduler) {
            g_scheduler->PrintTaskList();
        } else {
            tty.Write("Scheduler not initialized\n");
        }
        return;
    }

    // Built-in: kill thread
    if (String::strcmp(prog, (const int8_t*)"kill", 4) == 0 &&
        (prog[4] == 0) && argc >= 2) {
        uint32_t thread_id = 0;
        // Simple hex parsing for thread ID
        const int8_t* id_str = argv[1];
        for (int i = 0; id_str[i]; i++) {
            thread_id <<= 4;
            if (id_str[i] >= '0' && id_str[i] <= '9') {
                thread_id += id_str[i] - '0';
            } else if (id_str[i] >= 'a' && id_str[i] <= 'f') {
                thread_id += id_str[i] - 'a' + 10;
            } else if (id_str[i] >= 'A' && id_str[i] <= 'F') {
                thread_id += id_str[i] - 'A' + 10;
            }
        }
        
        if (SchedulerAPI::KillThread(thread_id)) {
            tty.Write("Thread killed successfully\n");
        } else {
            tty.Write("Failed to kill thread\n");
        }
        return;
    }

    // Built-in: suspend thread
    if (String::strcmp(prog, (const int8_t*)"suspend", 7) == 0 &&
        (prog[7] == 0) && argc >= 2) {
        uint32_t thread_id = 0;
        // Simple hex parsing for thread ID
        const int8_t* id_str = argv[1];
        for (int i = 0; id_str[i]; i++) {
            thread_id <<= 4;
            if (id_str[i] >= '0' && id_str[i] <= '9') {
                thread_id += id_str[i] - '0';
            } else if (id_str[i] >= 'a' && id_str[i] <= 'f') {
                thread_id += id_str[i] - 'a' + 10;
            } else if (id_str[i] >= 'A' && id_str[i] <= 'F') {
                thread_id += id_str[i] - 'A' + 10;
            }
        }
        
        if (SchedulerAPI::SuspendThread(thread_id)) {
            tty.Write("Thread suspended successfully\n");
        } else {
            tty.Write("Failed to suspend thread\n");
        }
        return;
    }

    // Built-in: resume thread
    if (String::strcmp(prog, (const int8_t*)"resume", 6) == 0 &&
        (prog[6] == 0) && argc >= 2) {
        uint32_t thread_id = 0;
        // Simple hex parsing for thread ID
        const int8_t* id_str = argv[1];
        for (int i = 0; id_str[i]; i++) {
            thread_id <<= 4;
            if (id_str[i] >= '0' && id_str[i] <= '9') {
                thread_id += id_str[i] - '0';
            } else if (id_str[i] >= 'a' && id_str[i] <= 'f') {
                thread_id += id_str[i] - 'a' + 10;
            } else if (id_str[i] >= 'A' && id_str[i] <= 'F') {
                thread_id += id_str[i] - 'A' + 10;
            }
        }

        if (SchedulerAPI::ResumeThread(thread_id)) {
            tty.Write("Thread resumed successfully\n");
        } else {
            tty.Write("Failed to resume thread\n");
        }
        return;
    }

    // Built-in: sleep current thread
    if (String::strcmp(prog, (const int8_t*)"sleep", 5) == 0 &&
        (prog[5] == 0) && argc >= 2) {
        uint32_t ms = 0;
        // Simple decimal parsing for milliseconds
        const int8_t* ms_str = argv[1];
        for (int i = 0; ms_str[i]; i++) {
            if (ms_str[i] >= '0' && ms_str[i] <= '9') {
                ms = ms * 10 + (ms_str[i] - '0');
            }
        }
        
        tty.Write("Sleeping for ");
        tty.WriteHex(ms);
        tty.Write(" ms...\n");
        SchedulerAPI::SleepThread(ms);
        return;
    }

    // Built-in: yield current task (if any)
    if (String::strcmp(prog, (const int8_t*)"yield", 5) == 0 &&
        (prog[5] == 0)) {
        tty.Write("Yielding CPU...\n");
        SchedulerAPI::YieldThread();
        return;
    }

    // Built-in: pipes command (show all pipes)
    if (String::strcmp(prog, (const int8_t*)"pipes", 5) == 0 &&
        (prog[5] == 0)) {
        if (g_pipe_manager) {
            g_pipe_manager->PrintAllPipes();
        } else {
            tty.Write("Pipe manager not initialized\n");
        }
        return;
    }

    // Built-in: mkpipe command (create pipe)
    if (String::strcmp(prog, (const int8_t*)"mkpipe", 6) == 0 &&
        (prog[6] == ' ' || prog[6] == 0)) {
        if (prog[6] == 0) {
            tty.Write("Usage: mkpipe <name> [buffer_size]\n");
            return;
        }
        
        // Find pipe name
        const int8_t* name_start = prog + 7;
        while (*name_start == ' ') name_start++; // Skip spaces
        
        if (*name_start == 0) {
            tty.Write("Usage: mkpipe <name> [buffer_size]\n");
            return;
        }
        
        // Find end of name
        const int8_t* name_end = name_start;
        while (*name_end && *name_end != ' ') name_end++;
        
        // Extract name
        char pipe_name[32];
        int name_len = name_end - name_start;
        if (name_len >= sizeof(pipe_name)) name_len = sizeof(pipe_name) - 1;
        for (int i = 0; i < name_len; i++) {
            pipe_name[i] = name_start[i];
        }
        pipe_name[name_len] = 0;
        
        uint32_t pipe_id = PipeAPI::CreatePipe(pipe_name);
        if (pipe_id) {
            tty.Write("Created pipe: ");
            tty.Write(pipe_name);
            tty.Write(" (ID: ");
            tty.WriteHex(pipe_id);
            tty.Write(")\n");
        } else {
            tty.Write("Failed to create pipe\n");
        }
        return;
    }

    // Built-in: rmpipe command (remove pipe)
    if (String::strcmp(prog, (const int8_t*)"rmpipe", 6) == 0 &&
        (prog[6] == ' ' || prog[6] == 0)) {
        if (prog[6] == 0) {
            tty.Write("Usage: rmpipe <name>\n");
            return;
        }
        
        // Find pipe name
        const int8_t* name_start = prog + 7;
        while (*name_start == ' ') name_start++; // Skip spaces
        
        if (*name_start == 0) {
            tty.Write("Usage: rmpipe <name>\n");
            return;
        }
        
        // Find end of name
        const int8_t* name_end = name_start;
        while (*name_end && *name_end != ' ') name_end++;
        
        // Extract name
        char pipe_name[32];
        int name_len = name_end - name_start;
        if (name_len >= sizeof(pipe_name)) name_len = sizeof(pipe_name) - 1;
        for (int i = 0; i < name_len; i++) {
            pipe_name[i] = name_start[i];
        }
        pipe_name[name_len] = 0;
        
        if (PipeAPI::DestroyPipe(pipe_name)) {
            tty.Write("Removed pipe: ");
            tty.Write(pipe_name);
            tty.Write("\n");
        } else {
            tty.Write("Failed to remove pipe or pipe not found\n");
        }
        return;
    }

    // Built-in: mqueues command (show all active message queues)
    if (String::strcmp(prog, (const int8_t*)"mqueues", 7) == 0 &&
        (prog[7] == 0)) {
        if (g_message_queue_manager) {
            g_message_queue_manager->PrintAllQueues();
        } else {
            tty.Write("Message queue manager not initialized\n");
        }
        return;
    }

    // Built-in: mkmq <name> [max_messages] [max_message_size]
    if (String::strcmp(prog, (const int8_t*)"mkmq", 4) == 0 &&
        (prog[4] == 0)) {
        if (argc < 2) {
            tty.Write("Usage: mkmq <name> [max_messages] [max_message_size]\n");
            return;
        }

        uint32_t max_messages = 64;
        uint32_t max_message_size = 256;

        if (argc >= 3) {
            const int8_t* s = argv[2];
            uint32_t v = 0;
            for (int i = 0; s[i]; ++i) {
                if (s[i] < '0' || s[i] > '9') break;
                v = v * 10u + (uint32_t)(s[i] - '0');
            }
            if (v > 0) max_messages = v;
        }
        if (argc >= 4) {
            const int8_t* s = argv[3];
            uint32_t v = 0;
            for (int i = 0; s[i]; ++i) {
                if (s[i] < '0' || s[i] > '9') break;
                v = v * 10u + (uint32_t)(s[i] - '0');
            }
            if (v > 0) max_message_size = v;
        }

        uint32_t qid = MessageQueueAPI::CreateQueue((const char*)argv[1], max_messages, max_message_size);
        if (qid) {
            tty.Write("Created message queue: ");
            tty.Write(argv[1]);
            tty.Write(" (ID: ");
            tty.WriteHex(qid);
            tty.Write(")\n");
        } else {
            tty.Write("Failed to create message queue\n");
        }
        return;
    }

    // Built-in: rmmq <name>
    if (String::strcmp(prog, (const int8_t*)"rmmq", 4) == 0 &&
        (prog[4] == 0)) {
        if (argc < 2) {
            tty.Write("Usage: rmmq <name>\n");
            return;
        }

        if (MessageQueueAPI::DestroyQueue((const char*)argv[1])) {
            tty.Write("Removed message queue: ");
            tty.Write(argv[1]);
            tty.Write("\n");
        } else {
            tty.Write("Failed to remove message queue or queue not found\n");
        }
        return;
    }

    // Built-in: mqsend <queue> <receiver_id> <payload>
    if (String::strcmp(prog, (const int8_t*)"mqsend", 6) == 0 &&
        (prog[6] == 0)) {
        if (argc < 4) {
            tty.Write("Usage: mqsend <queue> <receiver_id> <payload>\n");
            return;
        }

        uint32_t receiver_id = 0;
        const int8_t* rid = argv[2];
        int rid_start = 0;
        int rid_base = 10;
        if (rid[0] == '0' && (rid[1] == 'x' || rid[1] == 'X')) {
            rid_start = 2;
            rid_base = 16;
        }
        for (int i = rid_start; rid[i]; ++i) {
            char c = (char)rid[i];
            if (rid_base == 10) {
                if (c < '0' || c > '9') break;
                receiver_id = receiver_id * 10u + (uint32_t)(c - '0');
            } else {
                receiver_id <<= 4;
                if (c >= '0' && c <= '9') receiver_id += (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') receiver_id += (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') receiver_id += (uint32_t)(c - 'A' + 10);
                else break;
            }
        }

        char payload[256];
        int pos = 0;
        for (int i = 3; i < argc && pos < (int)sizeof(payload) - 1; ++i) {
            const int8_t* part = argv[i];
            for (int j = 0; part[j] && pos < (int)sizeof(payload) - 1; ++j) {
                payload[pos++] = (char)part[j];
            }
            if (i + 1 < argc && pos < (int)sizeof(payload) - 1) payload[pos++] = ' ';
        }
        payload[pos] = 0;

        bool ok = MessageQueueAPI::Send((const char*)argv[1], receiver_id, MSG_TYPE_COMMAND,
                                        payload, (uint32_t)(pos + 1), true);
        if (ok) {
            tty.Write("Message sent\n");
        } else {
            tty.Write("Failed to send message\n");
        }
        return;
    }

    // Built-in: mqrecv <queue> [max_bytes]
    if (String::strcmp(prog, (const int8_t*)"mqrecv", 6) == 0 &&
        (prog[6] == 0)) {
        if (argc < 2) {
            tty.Write("Usage: mqrecv <queue> [max_bytes]\n");
            return;
        }

        uint32_t max_bytes = 255;
        if (argc >= 3) {
            const int8_t* s = argv[2];
            uint32_t v = 0;
            for (int i = 0; s[i]; ++i) {
                if (s[i] < '0' || s[i] > '9') break;
                v = v * 10u + (uint32_t)(s[i] - '0');
            }
            if (v > 0 && v < 1024) max_bytes = v;
        }

        uint8_t msg_buf[1024];
        MessageType msg_type = MSG_TYPE_GENERIC;
        uint32_t bytes_read = 0;
        uint32_t sender_id = 0;
        uint32_t message_id = 0;
        bool ok = MessageQueueAPI::Receive((const char*)argv[1], &msg_type,
                                           msg_buf, max_bytes,
                                           &bytes_read, &sender_id,
                                           &message_id, false);
        if (!ok) {
            tty.Write("No message available\n");
            return;
        }

        tty.Write("Received message id=");
        tty.WriteHex(message_id);
        tty.Write(" from=");
        tty.WriteHex(sender_id);
        tty.Write(" type=");
        tty.WriteHex((uint32_t)msg_type);
        tty.Write(" bytes=");
        tty.WriteHex(bytes_read);
        tty.Write("\n");

        tty.Write("Payload: ");
        for (uint32_t i = 0; i < bytes_read; ++i) {
            char c = (char)msg_buf[i];
            if (c == 0) break;
            if (c < 32 || c > 126) c = '.';
            tty.PutChar(c);
        }
        tty.Write("\n");
        return;
    }

    // Built-in: help command
    if (String::strcmp(prog, (const int8_t*)"help", 4) == 0 &&
        (prog[4] == 0)) {
        if (kos::sys::RunIsolatedCommand(argc, argv, nullptr, 0, nullptr, true) !=
            kos::sys::kNotIsolatedCommand) return;
        tty.Write("KOS Shell Commands:\n");
        tty.Write("  help           - Show this help message\n");
        tty.Write("  PgUp / PgDn    - Review earlier output at the shell prompt\n");
    tty.Write("  clear          - Clear the text screen\n");
    tty.Write("  cls            - Alias for clear\n");
        tty.Write("  logo           - Show KOS logo in text mode\n");
        tty.Write("  logo32         - Show KOS logo on framebuffer\n");
    tty.Write("  gfxinfo        - Show framebuffer info (if available)\n");
    tty.Write("  gfxinit        - Initialize graphics: clear and draw logo\n");
    tty.Write("  gfxclear [hex] - Clear framebuffer to RRGGBB (default black)\n");
    tty.Write("  cursor [style] - Show or set cursor style (crosshair|triangle)\n");
    tty.Write("  mousespace [w h]- Calibrate mouse to desktop resolution\n");
    tty.Write("  mousespace auto - Auto calibrate mouse desktop space\n");
    tty.Write("  mousedbg on/off- Dump raw mouse bytes (IRQ/POLL)\n");
    tty.Write("  cursor [style] - Show or set cursor style (crosshair|triangle)\n");
        tty.Write("  lshw           - Hardware info: CPU, memory, display, network, audio, PCI\n");
    tty.Write("  reboot --confirm   - Reboot (root only)\n");
    tty.Write("  shutdown --confirm - Power off (root only)\n");
        
        
        tty.Write("  ps             - Show scheduler statistics\n");
        tty.Write("  threads        - Show detailed thread list\n");
        tty.Write("  yield          - Yield CPU to other tasks\n");
        tty.Write("  kill <id>      - Kill thread by ID (hex)\n");
        tty.Write("  suspend <id>   - Suspend thread by ID (hex)\n");
        tty.Write("  resume <id>    - Resume thread by ID (hex)\n");
        tty.Write("  sleep <ms>     - Sleep current thread (decimal ms)\n");
        tty.Write("  pipes          - Show all active pipes\n");
        tty.Write("  mkpipe <name>  - Create a new pipe\n");
        tty.Write("  rmpipe <name>  - Remove a pipe\n");
        tty.Write("  mqueues        - Show all active message queues\n");
        tty.Write("  mkmq <n> [m] [s]- Create message queue\n");
        tty.Write("  rmmq <name>    - Remove message queue\n");
        tty.Write("  mqsend <q> <r> <msg> - Send IPC message\n");
        tty.Write("  mqrecv <q> [n] - Receive IPC message\n");
        tty.Write("  runuser [args] - Run the bundled Ring 3 demo\n");
        tty.Write("  ./prog.uelf    - Execute an isolated ELF from your private folder\n");
        CommandRegistry::PrintHardwareDiagnosticsHelp();
        if (kos::kernel::LegacyExecutionEnabled()) tty.Write("  <cmd>          - Execute a trusted legacy ELF (Ring 0)\n");
        tty.Write("  whoami         - Print current user\n");
        tty.Write("  su <u> <p>     - Switch user (login)\n");
        tty.Write("  adduser <u> <p>- Add user (root)\n");
        tty.Write("  passwd <u> <p> - Change password (root or self)\n");
        return;
    }

    if (kos::sys::RunIsolatedCommand(argc, argv, nullptr, 0, nullptr, true) != kos::sys::kNotIsolatedCommand) return;
    if (!kos::kernel::LegacyExecutionEnabled()) {
        tty.Write("Protected mode: choose an isolated .uelf; Ring 0 programs are disabled\n");
        return;
    }
    // /bin/<prog>.elf, or a path such as ./hello or /home/hello.elf
    if (kos::fs::g_fs_ptr) {
        static uint8_t elfBuf[256*1024]; // 256 KB buffer for apps
        int8_t elfPath[176];
        int32_t n = kos::sys::ReadProgram(prog, elfBuf, sizeof(elfBuf), elfPath, sizeof(elfPath));
        if (n == kos::sys::kPathTooLong) { tty.Write("shell: program path too long\n"); return; }
        if (n > 0) {
            // Set args into system API for the app to read
            SetArgs(argc, argv, command);
            if (!ELFLoader::LoadAndExecute(elfBuf, (uint32_t)n)) {
                tty.Write("ELF load failed\n");
            }
            return;
        }
    }
    bool isPath = false;
    for (const char* c = prog; *c; ++c) if (*c == '/') isPath = true;
    tty.Write(isPath ? "No such program: " : "Command not found: ");
    tty.Write(prog);
    tty.PutChar('\n');
    
       
}

