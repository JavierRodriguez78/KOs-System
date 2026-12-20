#include <kernel/trusted_utc.hpp>
#include <process/timer.hpp>

namespace kos::kernel::utc {
namespace {
Tracker tracker;
uint32_t lock = 0;

bool ReadUtc(uint64_t& out) {
    arch::x86::hardware::rtc::DateTime civil{};
    return arch::x86::hardware::rtc::RTC::TryReadTrusted(civil) && CivilToUnix(civil, out);
}
}

void Initialize(uint64_t reference) {
    uint64_t seconds = 0;
    const bool usable = reference && ReadUtc(seconds);
    tracker.Start(reference, usable, seconds, process::PIT::TickCount(), process::PIT::GetFrequency());
}

kos_user_utc_info_t Snapshot() {
    // IRQ syscall context: fail closed on concurrent observations instead of waiting.
    if (__atomic_exchange_n(&lock, 1u, __ATOMIC_ACQUIRE)) {
        return {sizeof(kos_user_utc_info_t), KOS_UTC_BUSY, 0, 0, 0};
    }
    uint64_t seconds = 0;
    const bool usable = tracker.state == KOS_UTC_TRUSTED && ReadUtc(seconds);
    const auto copy = tracker.Observe(usable, seconds, process::PIT::TickCount(),
                                      process::PIT::GetFrequency());
    __atomic_store_n(&lock, 0u, __ATOMIC_RELEASE);
    return copy;
}
}
