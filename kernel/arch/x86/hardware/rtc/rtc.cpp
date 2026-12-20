#include <arch/x86/hardware/rtc/rtc.hpp>
#include <arch/x86/hardware/rtc/rtc_constants.hpp>
#include <arch/x86/hardware/port/port8bit.hpp>

using namespace kos::common;
using namespace kos::arch::x86::hardware::rtc;
using namespace kos::arch::x86::hardware::port;

// CMOS ports
static Port8Bit cmosAddress(CMOS_ADDRESS_PORT);
static Port8Bit cmosData(CMOS_DATA_PORT);

// Read a byte from the specified CMOS register
static inline uint8_t cmos_read(uint8_t reg) {
    // Disable NMI (set bit 7) when selecting register
    cmosAddress.Write(reg | NMI_DISABLE_MASK);
    return cmosData.Read();
}

// Check if RTC is currently updating
static inline bool rtc_is_updating() {
    cmosAddress.Write(CMOS_REG_STATUS_A | NMI_DISABLE_MASK);
    return (cmosData.Read() & RTC_UPDATE_IN_PROGRESS_BIT) != 0; // Update-In-Progress bit
}

namespace {
volatile uint32_t rtc_lock = 0;

struct RawTime { uint8_t sec, min, hour, day, mon, yr, mode, validity; };

bool Sample(RawTime& value) {
    if (rtc_is_updating()) return false;
    value = {cmos_read(CMOS_REG_SECONDS), cmos_read(CMOS_REG_MINUTES),
             cmos_read(CMOS_REG_HOURS), cmos_read(CMOS_REG_DAY),
             cmos_read(CMOS_REG_MONTH), cmos_read(CMOS_REG_YEAR),
             cmos_read(CMOS_REG_STATUS_B), cmos_read(0x0d)};
    return !rtc_is_updating();
}

bool Decode(RawTime v, DateTime& out) {
    const bool is_24h = (v.mode & RTC_FORMAT_24H_BIT) != 0;
    const bool pm = !is_24h && (v.hour & RTC_PM_BIT);
    if (!is_24h) v.hour &= RTC_HOUR_MASK;
    if (!(v.mode & RTC_FORMAT_BINARY_BIT)) {
        auto bcd = [](uint8_t& field) {
            if ((field & 15u) > 9 || (field >> 4) > 9) return false;
            field = ((field >> 4) * 10u) + (field & 15u);
            return true;
        };
        if (!bcd(v.sec) || !bcd(v.min) || !bcd(v.hour) ||
            !bcd(v.day) || !bcd(v.mon) || !bcd(v.yr))
            return false;
    }
    if (!is_24h) {
        if (v.hour < 1 || v.hour > 12) return false;
        v.hour = (v.hour % 12u) + (pm ? 12u : 0u);
    }
    if (v.yr > 99 || v.mon < 1 || v.mon > 12 || v.hour > 23 ||
        v.day < 1 || v.min > 59 || v.sec > 59) return false;
    const uint16_t year = RTC_BASE_CENTURY + v.yr;
    static constexpr uint8_t month_days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    const bool leap = year % 4u == 0 && (year % 100u != 0 || year % 400u == 0);
    if (v.day > month_days[v.mon-1] + (v.mon == 2 && leap)) return false;
    out = {year, v.mon, v.day, v.hour, v.min, v.sec};
    return true;
}

bool TryReadImpl(DateTime& out, bool requireValid) {
    uint32_t flags;
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    bool ok = false;
    if (__sync_lock_test_and_set(&rtc_lock, 1u) == 0u) {
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            RawTime a{}, b{};
            if (Sample(a) && Sample(b) && a.sec == b.sec && a.min == b.min &&
                a.hour == b.hour && a.day == b.day && a.mon == b.mon &&
                a.yr == b.yr && a.mode == b.mode && a.validity == b.validity) {
                // Register D VRT indicates valid RAM/time; register B SET freezes updates.
                ok = (!requireValid || ((b.validity & 0x80u) && !(b.mode & 0x80u))) &&
                     Decode(b, out);
                break;
            }
        }
        __sync_lock_release(&rtc_lock);
    }
    if (flags & 0x200u) asm volatile("sti" ::: "memory");
    return ok;
}

}

bool RTC::TryRead(DateTime& out) { return TryReadImpl(out, false); }
bool RTC::TryReadTrusted(DateTime& out) { return TryReadImpl(out, true); }

void RTC::Read(DateTime& out) {
    out = {};
    (void)TryRead(out);
}
