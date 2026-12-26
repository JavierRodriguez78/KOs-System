// Time zones for the desktop's clocks. KOs keeps the RTC in UTC
// (trusted_utc.hpp); local time is UTC plus the zone's offset, and its
// summer time where the zone has one. A small built-in table, not the tz
// database: each zone has one standard offset and one summer-time rule, as
// they stand today. kernel/docs/date_time.md.
//
// Plain C++ with no kernel calls: the host tests build it as it is. The
// chosen zone and /etc/TIME.CFG are in time_zone_config.cpp.
#ifndef KOS_KERNEL_TIME_ZONE_HPP
#define KOS_KERNEL_TIME_ZONE_HPP

#include <common/types.hpp>

namespace kos { namespace kernel { namespace tz {

using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::int16_t;
using kos::common::uint32_t;
using kos::common::int32_t;
using kos::common::int64_t;

struct Civil {
    uint16_t year = 1970;
    uint8_t month = 1, day = 1;          // 1-12, 1-31
    uint8_t hour = 0, minute = 0, second = 0;
};

enum class DstRule : uint8_t {
    None,
    EU,     // last Sunday of March to last Sunday of October, at 01:00 UTC
    US,     // second Sunday of March to first Sunday of November, at 02:00 local
    AU,     // first Sunday of October to first Sunday of April, at 02:00 standard (south)
    NZ,     // last Sunday of September to first Sunday of April, at 02:00 standard
};

struct Zone {
    const char* name;           // as the tz database calls it
    int16_t offset_min;         // standard time, east of UTC
    const char* abbr;           // standard time's abbreviation
    const char* dst_abbr;       // summer time's (nullptr without one)
    DstRule rule;
};

uint32_t ZoneCount();
const Zone& ZoneAt(uint32_t i);          // 0 is UTC
int32_t FindZone(const char* name);      // -1 if not in the table
// The zone of a country (ISO 3166 alpha-2, "ES"), -1 if the table has none.
// `several` (optional): the country spans more zones, and this is its most
// populous one
int32_t ZoneForCountry(const char* cc, bool* several = nullptr);

// Days since 1970-01-01 and back (proleptic Gregorian)
int64_t DaysFromCivil(int32_t y, uint32_t m, uint32_t d);
void CivilFromDays(int64_t days, int32_t& y, uint32_t& m, uint32_t& d);
int64_t ToUnix(const Civil& c);
void FromUnix(int64_t seconds, Civil& out);

bool IsLeap(int32_t y);
uint32_t DaysInMonth(int32_t y, uint32_t m);
uint32_t Weekday(int32_t y, uint32_t m, uint32_t d);     // 0 Monday ... 6 Sunday

struct Local {
    Civil time;
    int32_t offset_min = 0;     // in force, summer time included
    bool dst = false;
    const char* abbr = "UTC";
};
// The local time in `zone` of a UTC time
Local ToLocal(const Civil& utc, const Zone& zone);
bool InSummerTime(int64_t utc_seconds, const Zone& zone);

// "UTC+01:00", "UTC-03:30", "UTC" for 0
void FormatOffset(int32_t offset_min, char* out, uint32_t size);

}}}  // namespace kos::kernel::tz

#endif
