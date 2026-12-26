#include <console/shell.hpp>
#include <console/tty.hpp>
#include <console/neofetch.hpp>
#include <lib/string.hpp>
#include <kernel/boot_options.hpp>
#include <application/app.hpp>
#include <lib/stdio.hpp>
#include <net/mac_cli.h>
#include <net/mac_command.hpp>
#include <lib/sysapi.hpp>
#include <drivers/net/e1000/e1000_poll.h>

using namespace kos::common;
using namespace kos::console;
using namespace kos::lib;

namespace kos{
    namespace console{

        // Command registry implementation
        static const int32_t MAX_COMMANDS = 32;
        static CommandEntry commandTable[MAX_COMMANDS];
        static int32_t commandCount = 0;

        void CommandRegistry::Register(const int8_t* name, void (*entry)()) {
            if (commandCount < MAX_COMMANDS) {
                commandTable[commandCount].name = name;
                commandTable[commandCount].entry = entry;
                commandCount++;
            }
        }

        void (*CommandRegistry::Find(const int8_t* name))() {
            for (int32_t i = 0; i < commandCount; ++i) {
            
                if (String::strcmp(reinterpret_cast<const uint8_t*>(commandTable[i].name), reinterpret_cast<const uint8_t*>(name)) == 0) {
                    return commandTable[i].entry;
                }
            }
            return nullptr;
        }

        // --- Built-in commands for testing ---
        // neofetch-style: the logo and the system's details
        static void cmd_hello() {
            kos::console::PrintNeofetch();
        }

        static void cmd_mac() {
            const auto* t = kos::sys::table();
            const auto argc = t->get_argc();
            const auto* option = t->get_arg(1);
            const auto action = mac_cli_action(argc, option);
#ifndef KOS_BUILD_APPS
            if (!kos::kernel::LegacyExecutionEnabled() &&
                action != KOS_MAC_RANDOM && action != KOS_MAC_RESTORE) {
                if (argc < 1 || argc > 2) {
                    TTY::Write("Usage: mac [status|random|restore]\n");
                    return;
                }
                const int8_t* argv[] = {reinterpret_cast<const int8_t*>("mac"), option};
                (void)kos::sys::RunIsolatedCommand(argc, argv);
                return;
            }
#endif
            (void)kos::net::MacCommand(action);
        }

        static void cmd_clear() {
            if (kos::sys::table()->get_argc() != 1) {
                TTY::Write("Usage: clear\n");
                return;
            }
            TTY::ClearShell();
        }

        static void cmd_rxsnap() {
            if (!kos::kernel::LegacyExecutionEnabled()) {
                TTY::Write("rxsnap: LEGACY only; use ifconfig for interface status\n");
                return;
            }
            if (kos::sys::table()->get_argc() != 1) {
                TTY::Write("usage: rxsnap\n");
                return;
            }
            TTY::Write("Capturing E1000 RX snapshot...\n");
            e1000_rx_snapshot();
            TTY::Write("Snapshot logged to kernel logger\n");
        }

        void CommandRegistry::PrintHardwareDiagnosticsHelp() {
            if (!kos::kernel::LegacyExecutionEnabled()) return;
#ifndef KOS_BUILD_APPS
            TTY::Write("  netstats       - Ring 3 E1000 software counters\n");
#endif
            TTY::Write("  rxsnap         - E1000 RX register snapshot (LEGACY)\n");
        }

        // Weak declarations for optional app_* commands.
        extern "C" void app_ls() __attribute__((weak));
        extern "C" void app_mkdir() __attribute__((weak));
        extern "C" void app_pwd() __attribute__((weak));
        extern "C" void app_cat() __attribute__((weak));
        extern "C" void app_ifconfig() __attribute__((weak));
        extern "C" void app_tree() __attribute__((weak));


        void CommandRegistry::Init() {
            // Register built-in demo commands
            Register((const int8_t*)"hello", &cmd_hello);
            Register((const int8_t*)"neofetch", &cmd_hello);
            Register((const int8_t*)"mac", &cmd_mac);
            Register((const int8_t*)"clear", &cmd_clear);
            Register((const int8_t*)"cls", &cmd_clear);
            // The raw diagnostic is deliberately available only as a bare
            // command in explicit LEGACY mode. Protected mode and exact
            // installed paths always use the verified redacted ELF.
            if (kos::kernel::LegacyExecutionEnabled())
                Register((const int8_t*)"rxsnap", &cmd_rxsnap);
            // Protected-mode echo, pwd and ifconfig are dispatched as Ring 3 applets.

            // Register embedded application commands if linked into kernel
            if (kos::kernel::LegacyExecutionEnabled() && app_ls) {
                Register((const int8_t*)"ls", app_ls);
                Register((const int8_t*)"dir", app_ls);
            }
            if (kos::kernel::LegacyExecutionEnabled() && app_mkdir) Register((const int8_t*)"mkdir",  app_mkdir);
            if (kos::kernel::LegacyExecutionEnabled() && app_pwd) Register((const int8_t*)"pwd",    app_pwd);
            if (kos::kernel::LegacyExecutionEnabled() && app_cat) Register((const int8_t*)"cat",    app_cat);
            if (kos::kernel::LegacyExecutionEnabled() && app_ifconfig) Register((const int8_t*)"ifconfig", app_ifconfig);
            if (kos::kernel::LegacyExecutionEnabled() && app_tree) Register((const int8_t*)"tree",   app_tree);
            // Add more here as they are exposed via app.hpp
        }

    }
}
