#include <kernel/power.hpp>
#include <kernel/boot_options.hpp>
#include <console/tty.hpp>
#include <lib/serial.hpp>
#include <lib/string.hpp>
#include <lib/sysapi.hpp>
#include <process/cpu0.hpp>
#include <services/user_service.hpp>

namespace kos::kernel::power {
namespace {
    bool busy = false;

    void out8(uint16_t port, uint8_t value) {
        asm volatile("outb %0, %1" :: "a"(value), "Nd"(port));
    }
    void out16(uint16_t port, uint16_t value) {
        asm volatile("outw %0, %1" :: "a"(value), "Nd"(port));
    }
    uint8_t in8(uint16_t port) {
        uint8_t value;
        asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
        return value;
    }
}

bool IsAuthorized() {
    const auto* users = kos::services::GetUserService();
    return users && users->CurrentUser() && users->IsSuperuser();
}

bool Confirmed(Action action) {
    kos::process::Cpu0Scope cpu0;
    if (!IsAuthorized() || __atomic_test_and_set(&busy, __ATOMIC_ACQUIRE)) return false;
    kos::lib::serial_write(action == Action::Restart
        ? "power: confirmed restart\n" : "power: confirmed shutdown\n");
    if (action == Action::Restart) {
        // Existing PC keyboard-controller reset, with a bounded wait.
        for (unsigned attempt = 0; attempt < 65536; ++attempt) {
            if (!(in8(0x64) & 2)) {
                out8(0x64, 0xFE);
                break;
            }
        }
    } else {
        // Existing virtual machine power-off convention.
        out16(0x604, 0x2000);
        out16(0xB004, 0x2000);
    }
    // If the platform did not perform the requested transition, return to
    // the caller rather than halting a running system or forcing a fault.
    __atomic_clear(&busy, __ATOMIC_RELEASE);
    return false;
}

bool HandleConsole(int32_t argc, const int8_t* const* argv, bool interactive) {
    if (argc < 1) return false;
    using kos::lib::String;
    using kos::console::TTY;
    const bool restart = String::strcmp(argv[0], "reboot") == 0;
    if (!restart && String::strcmp(argv[0], "shutdown") != 0) return false;
    if (!interactive || !IsAuthorized()) {
        TTY::Write("power: interactive root session required\n");
        return true;
    }
    const bool explicitConsent = argc == 2 && String::strcmp(argv[1], "--confirm") == 0;
    if (!kos::kernel::LegacyExecutionEnabled()) {
        int32_t code = 1;
        if (kos::sys::RunBundledPowerCommand(argc, argv, &code) != 0 || code != 0 || !explicitConsent)
            return true;
    } else if (!explicitConsent) {
        TTY::Write(argc == 2 && String::strcmp(argv[1], "--cancel") == 0
            ? "power: cancelled\n" : (restart ? "Usage: reboot --confirm\n" : "Usage: shutdown --confirm\n"));
        return true;
    }
    if (!Confirmed(restart ? Action::Restart : Action::PowerOff))
        TTY::Write("power: platform did not complete the request\n");
    return true;
}
}
