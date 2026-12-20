#pragma once

#include <arch/x86/hardware/rtc/rtc.hpp>
#include <kos/user_system.h>

namespace kos::kernel::utc {
using namespace kos::common;

uint64_t ParseBootReference(const char* args);
bool CivilToUnix(const arch::x86::hardware::rtc::DateTime& civil, uint64_t& seconds);

/* Pure state machine shared with host tests. The PIT tick rate must remain
   fixed, and the 24-hour lease keeps the counter well below wrap. */
struct Tracker {
    uint64_t anchorSeconds = 0, lastSeconds = 0;
    uint32_t anchorTicks = 0, lastTicks = 0, hz = 0;
    uint32_t state = KOS_UTC_NOT_CONFIGURED;

    void Start(uint64_t reference, bool usable, uint64_t seconds, uint32_t ticks, uint32_t rate);
    kos_user_utc_info_t Observe(bool usable, uint64_t seconds, uint32_t ticks, uint32_t rate);
};

void Initialize(uint64_t reference);
kos_user_utc_info_t Snapshot();
}
