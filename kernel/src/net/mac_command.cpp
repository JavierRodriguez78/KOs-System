#include <net/mac_command.hpp>
#include <net/nic.hpp>
#include <kos/mac.h>
#include <console/tty.hpp>
#include <services/user_service.hpp>
#include <services/network_manager.hpp>
#include <process/cpu0.hpp>
#include <ui/framework.hpp>

using kos::console::TTY;

namespace {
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
} // namespace

int32_t kos::net::MacCommand(uint32_t action) {
    kos::process::Cpu0Scope scope;
    if (action > KOS_MAC_RESTORE) { TTY::Write("Usage: mac [random|restore]\n"); return 2; }
    const bool random = action == KOS_MAC_RANDOM, restore = action == KOS_MAC_RESTORE;
    int32_t status = 0;
    auto* user = kos::services::GetUserService();
    if ((random || restore) && (!user || !user->IsSuperuser())) {
        TTY::Write("mac: changing the address requires root.\n"); return 1;
    }
    uint8_t active[6], original[6];
    if (!kos_nic_get_mac(active) || !kos_nic_get_original_mac(original)) {
        TTY::Write("mac: no supported Ethernet adapter.\n"); return 1;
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
            if (!unique) { TTY::Write("mac: could not generate a different address.\n"); return 1; }
        }
        TTY::Write("Changing Ethernet MAC (existing connections may drop)...\n");
        bool reused = false;
        if (const auto* error = kos::services::NetworkManagerService::ChangeMac(next, random ? &reused : nullptr)) {
            TTY::Write("mac: "); TTY::Write(error); TTY::Write("\n");
            status = 1;
        } else if (reused) {
            TTY::Write("DHCP did not offer a fresh lease; reused a previous random MAC.\n");
        }
        kos_nic_get_mac(active);
        kos::ui::RequestRedraw();
    }
    char label[18];
    kos_nic_format_mac(active, label);
    TTY::Write("Active:   "); TTY::Write(label); TTY::Write("\n");
    kos_nic_format_mac(original, label);
    TTY::Write("Original: "); TTY::Write(label); TTY::Write("\n");
    return status;
}
