#include <console/shell.hpp>
#include <console/tty.hpp>
#include <lib/string.hpp>
#include <application/app.hpp>
#include <net/nic.hpp>
#include <lib/stdio.hpp>
#include <services/user_service.hpp>
#include <services/network_manager.hpp>
#include <process/cpu0.hpp>
#include <ui/framework.hpp>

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
        static void cmd_hello() {
            TTY tty;
            tty.Write("Hello from /Bin/hello!\n");
        }

        static bool equal_arg(const int8_t* a, const char* b) {
            if (!a) return false;
            while (*a && *a == *b) { ++a; ++b; }
            return *a == *b;
        }

        static uint64_t mac_entropy() {
            uint32_t eax = 1, ebx, ecx, edx;
            asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
            if (ecx & (1u << 30)) {
                uint32_t words[2];
                int n = 0;
                for (int tries = 0; tries < 16 && n < 2; ++tries) {
                    unsigned char ok;
                    uint32_t v;
                    asm volatile("rdrand %0; setc %1" : "=r"(v), "=qm"(ok) :: "cc");
                    if (ok) words[n++] = v;
                }
                if (n == 2) return (uint64_t(words[1]) << 32) | words[0];
            }
            // Timing variation for CPUs without a hardware RNG (not for secrets).
            uint32_t lo, hi;
            asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
            static uint64_t sequence = 0;
            uint64_t z = ((uint64_t(hi) << 32) | lo) + ++sequence * 0x9E3779B97F4A7C15ull;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            return z ^ (z >> 31);
        }

        static void cmd_mac() {
            kos::process::Cpu0Scope scope;
            const auto* t = kos::sys::table();
            const auto argc = t->get_argc();
            const auto* arg = t->get_arg(1);
            const bool random = argc == 2 && equal_arg(arg, "random");
            const bool restore = argc == 2 && equal_arg(arg, "restore");
            if (argc != 1 && !random && !restore) { TTY::Write("Usage: mac [random|restore]\n"); return; }
            auto* user = kos::services::GetUserService();
            if ((random || restore) && (!user || !user->IsSuperuser())) {
                TTY::Write("mac: changing the address requires root.\n"); return;
            }
            uint8_t active[6], original[6];
            if (!kos_nic_get_mac(active) || !kos_nic_get_original_mac(original)) {
                TTY::Write("mac: no supported Ethernet adapter.\n"); return;
            }
            if (random || restore) {
                uint8_t next[6];
                if (restore) for (int i = 0; i < 6; ++i) next[i] = original[i];
                else {
                    bool unique = false;
                    for (int attempt = 0; attempt < 8 && !unique; ++attempt) {
                        auto bits = mac_entropy();
                        bool same_active = true, same_original = true;
                        for (int i = 0; i < 6; ++i) {
                            next[i] = uint8_t(bits >> (i * 8));
                            if (i == 0) next[i] = (next[i] & 0xFCu) | 2u; // local, unicast
                            if (next[i] != active[i]) same_active = false;
                            if (next[i] != original[i]) same_original = false;
                        }
                        unique = !same_active && !same_original;
                    }
                    if (!unique) { TTY::Write("mac: could not generate a different address.\n"); return; }
                }
                TTY::Write("Changing Ethernet MAC (existing connections may drop)...\n");
                if (const auto* error = kos::services::NetworkManagerService::ChangeMac(next)) {
                    TTY::Write("mac: "); TTY::Write(error); TTY::Write("\n");
                }
                kos_nic_get_mac(active);
                kos::ui::RequestRedraw();
            }
            char label[18];
            kos_nic_format_mac(active, label);
            TTY::Write("Active:   "); TTY::Write(label); TTY::Write("\n");
            kos_nic_format_mac(original, label);
            TTY::Write("Original: "); TTY::Write(label); TTY::Write("\n");
        }

        // Weak declarations for optional app_* commands.
        extern "C" void app_ls() __attribute__((weak));
        extern "C" void app_mkdir() __attribute__((weak));
        extern "C" void app_pwd() __attribute__((weak));
        extern "C" void app_clear() __attribute__((weak));
        extern "C" void app_cat() __attribute__((weak));
        extern "C" void app_reboot() __attribute__((weak));
        extern "C" void app_ifconfig() __attribute__((weak));
        extern "C" void app_tree() __attribute__((weak));


        void CommandRegistry::Init() {
            // Register built-in demo commands
            Register((const int8_t*)"hello", &cmd_hello);
            Register((const int8_t*)"mac", &cmd_mac);
            // 'echo' is provided by /bin/echo.elf (real argument handling).

            // Register embedded application commands if linked into kernel
            if (app_ls)      Register((const int8_t*)"ls",     app_ls);
            if (app_mkdir)   Register((const int8_t*)"mkdir",  app_mkdir);
            if (app_pwd)     Register((const int8_t*)"pwd",    app_pwd);
            if (app_clear)   Register((const int8_t*)"clear",  app_clear);
            if (app_cat)     Register((const int8_t*)"cat",    app_cat);
            if (app_reboot)  Register((const int8_t*)"reboot", app_reboot);
            if (app_ifconfig)Register((const int8_t*)"ifconfig", app_ifconfig);
            if (app_tree)    Register((const int8_t*)"tree",   app_tree);
            // Add more here as they are exposed via app.hpp
        }

    }
}
