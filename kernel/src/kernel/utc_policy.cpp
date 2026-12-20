#include <kernel/trusted_utc.hpp>

namespace kos::kernel::utc {
namespace {
constexpr uint64_t kMinEpoch = 1577836800ull;  // 2020-01-01
constexpr uint64_t kMaxEpoch = 4102444799ull;  // 2099-12-31 23:59:59
constexpr uint32_t kBootTolerance = 15, kDriftTolerance = 4;
constexpr uint32_t kLeaseSeconds = 24 * 60 * 60;
constexpr uint32_t kUncertaintySeconds = kBootTolerance + kDriftTolerance + 1;

bool IsSpace(char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; }
bool IsEpoch(uint64_t n) { return n >= kMinEpoch && n <= kMaxEpoch; }
uint64_t Difference(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }
bool Leap(uint32_t y) { return y % 4u == 0 && (y % 100u != 0 || y % 400u == 0); }
}

uint64_t ParseBootReference(const char* args) {
    constexpr char key[] = "utc_reference=";
    uint64_t reference = 0;
    bool seen = false;
    if (!args) return 0;
    while (*args) {
        while (IsSpace(*args)) ++args;
        const char* start = args;
        while (*args && !IsSpace(*args)) ++args;
        const char* p = start;
        unsigned i = 0;
        while (p != args && key[i] && *p == key[i]) { ++p; ++i; }
        if (key[i]) continue;
        if (seen || args - p != 10) return 0;
        seen = true;
        while (p != args) {
            if (*p < '0' || *p > '9') return 0;
            reference = reference * 10u + static_cast<unsigned>(*p++ - '0');
        }
        if (!IsEpoch(reference)) return 0;
    }
    return reference;
}

bool CivilToUnix(const arch::x86::hardware::rtc::DateTime& c, uint64_t& out) {
    if (c.year < 2020 || c.year > 2099 || c.month < 1 || c.month > 12 ||
        !c.day || c.hour > 23 || c.minute > 59 || c.second > 59) return false;
    constexpr uint8_t daysInMonth[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (c.day > static_cast<unsigned>(daysInMonth[c.month - 1]) +
                (c.month == 2 && Leap(c.year))) return false;
    uint32_t days = c.day - 1u;
    for (uint32_t m = 1; m < c.month; ++m)
        days += daysInMonth[m - 1] + (m == 2 && Leap(c.year));
    for (uint32_t y = 1970; y < c.year; ++y) days += 365u + Leap(y);
    out = days * 86400ull + c.hour * 3600u + c.minute * 60u + c.second;
    return true;
}

void Tracker::Start(uint64_t reference, bool usable, uint64_t seconds, uint32_t ticks, uint32_t rate) {
    *this = {};
    if (!IsEpoch(reference)) return;
    if (!usable || !IsEpoch(seconds) || rate == 0 || rate > 10000) {
        state = KOS_UTC_RTC_INVALID;
        return;
    }
    if (Difference(reference, seconds) > kBootTolerance) { state = KOS_UTC_DRIFT; return; }
    anchorSeconds = lastSeconds = seconds;
    anchorTicks = lastTicks = ticks;
    hz = rate;
    state = KOS_UTC_TRUSTED;
}

kos_user_utc_info_t Tracker::Observe(bool usable, uint64_t seconds, uint32_t ticks, uint32_t rate) {
    kos_user_utc_info_t answer{sizeof(answer), state, 0, 0, 0};
    if (state != KOS_UTC_TRUSTED) return answer;
    if (ticks < lastTicks || rate != hz) {
        state = answer.status = KOS_UTC_DRIFT;
        return answer;
    }
    lastTicks = ticks;
    const uint32_t elapsed = (ticks - anchorTicks) / hz;
    if (elapsed >= kLeaseSeconds) {
        state = answer.status = KOS_UTC_EXPIRED;
        return answer;
    }
    if (!usable || !IsEpoch(seconds)) {
        answer.status = KOS_UTC_RTC_INVALID;
        return answer;  // no cached time during a failed hardware read
    }
    if (seconds < lastSeconds || Difference(seconds, anchorSeconds + elapsed) > kDriftTolerance) {
        state = answer.status = KOS_UTC_DRIFT;
        return answer;
    }
    lastSeconds = seconds;
    answer.unix_seconds = seconds;
    answer.uncertainty_seconds = kUncertaintySeconds;
    return answer;
}
}
