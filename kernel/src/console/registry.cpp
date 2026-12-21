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
#include <drivers/audio/hda/hda_driver.hpp>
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

        using kos::drivers::audio::hda::HdaDriver;

        static void PrintDiagnosticLine(void*, const char* line) {
            TTY::Write(line);
            TTY::Write("\n");
        }

#ifndef KOS_BUILD_APPS
        static void cmd_netstats() {
            if (kos::sys::table()->get_argc() != 1) {
                TTY::Write("usage: netstats\n");
                return;
            }
            using namespace kos::drivers::net::e1000;
            E1000Driver::Health h{};
            E1000Driver::TxStats tx{};
            E1000Driver::RxStats rx{};
            if (!ReadCounters(h, tx, rx)) {
                TTY::Write("netstats: e1000 inactive\n");
                return;
            }
            char line[256];
            kos::sys::snprintf(line, sizeof(line),
                "e1000 link %s (down=%u up=%u)\n", h.online ? "up" : "down", h.link_down, h.link_up);
            TTY::Write(line);
            kos::sys::snprintf(line, sizeof(line),
                "TX queued=%u complete=%u pending=%u full=%u invalid=%u errors=%u unavailable=%u canceled=%u\n",
                tx.queued, tx.reclaimed, tx.pending, tx.full, tx.invalid, tx.errors, h.tx_unavailable, h.tx_canceled);
            TTY::Write(line);
            kos::sys::snprintf(line, sizeof(line),
                "RX delivered=%u descriptors=%u length=%u errors=%u fragments=%u pressure=%u missed=%u\n",
                rx.delivered, rx.processed, rx.bad_length, rx.descriptor_error, rx.fragmented, rx.ring_pressure, rx.missed);
            TTY::Write(line);
            kos::sys::snprintf(line, sizeof(line),
                "Recovery watchdog=%u reset=%u failed=%u\n", h.watchdog, h.resets, h.reset_failures);
            TTY::Write(line);
        }
#endif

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

        static void cmd_hdainfo() {
            if (!kos::kernel::LegacyExecutionEnabled()) {
                TTY::Write("hdainfo: LEGACY only; use lshw for audio inventory\n");
                return;
            }
            if (kos::sys::table()->get_argc() != 1) {
                TTY::Write("usage: hdainfo\n");
                return;
            }
            HdaDriver::Describe(PrintDiagnosticLine, nullptr);
        }

        // Reject malformed or overflowing decimal parameters, including trailing
        // text. Even in legacy mode, do not claim the output for invalid input.
        static bool ParseDiagnosticNumber(const int8_t* arg, uint32_t limit, uint32_t& value) {
            if (!arg || !*arg) return false;
            uint32_t n = 0;
            for (; *arg; ++arg) {
                if (*arg < '0' || *arg > '9') return false;
                const uint32_t digit = static_cast<uint32_t>(*arg - '0');
                if (n > limit / 10 || (n == limit / 10 && digit > limit % 10)) return false;
                n = n * 10 + digit;
            }
            value = n;
            return true;
        }

        static void cmd_hdatone() {
            if (!kos::kernel::LegacyExecutionEnabled()) {
                TTY::Write("hdatone: LEGACY only; use audiodemo play HZ MS\n");
                return;
            }
            const auto* t = kos::sys::table();
            const auto argc = t->get_argc();
            uint32_t hz = 440, ms = 2000, stall = 0;
            if (argc > 4 ||
                (argc > 1 && (!ParseDiagnosticNumber(t->get_arg(1), 20000, hz) || hz < 20)) ||
                (argc > 2 && (!ParseDiagnosticNumber(t->get_arg(2), 60000, ms) || ms == 0)) ||
                (argc > 3 && !ParseDiagnosticNumber(t->get_arg(3), 10000, stall))) {
                TTY::Write("usage: hdatone [20..20000 Hz] [1..60000 ms] [stall 0..10000 ms]\n");
                return;
            }
            HdaDriver::PlayTone(hz, ms, stall, PrintDiagnosticLine, nullptr);
        }

        void CommandRegistry::PrintHardwareDiagnosticsHelp() {
            if (!kos::kernel::LegacyExecutionEnabled()) return;
#ifndef KOS_BUILD_APPS
            TTY::Write("  netstats       - E1000 software counters\n");
#endif
            TTY::Write("  rxsnap         - E1000 RX register snapshot (LEGACY)\n");
            TTY::Write("  hdainfo        - HDA controller and codec topology (LEGACY)\n");
            TTY::Write("  hdatone [hz] [ms] [stall_ms] - Driver test tone (LEGACY)\n");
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
#ifndef KOS_BUILD_APPS
            Register((const int8_t*)"netstats", &cmd_netstats);
#endif
            Register((const int8_t*)"rxsnap", &cmd_rxsnap);
            Register((const int8_t*)"hdainfo", &cmd_hdainfo);
            Register((const int8_t*)"hdatone", &cmd_hdatone);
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
