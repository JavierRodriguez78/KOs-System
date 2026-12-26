// Time zones for the desktop's clocks. See include/kernel/time_zone.hpp.
#include <kernel/time_zone.hpp>

namespace kos { namespace kernel { namespace tz {

namespace {

// Offsets and rules as of 2026. Mexico has had no summer time since 2022.
const Zone kZones[] = {
    { "UTC", 0, "UTC", nullptr, DstRule::None },
    { "Europe/London", 0, "GMT", "BST", DstRule::EU },
    { "Europe/Dublin", 0, "GMT", "IST", DstRule::EU },
    { "Europe/Lisbon", 0, "WET", "WEST", DstRule::EU },
    { "Atlantic/Canary", 0, "WET", "WEST", DstRule::EU },
    { "Europe/Madrid", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Paris", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Brussels", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Amsterdam", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Berlin", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Zurich", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Rome", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Vienna", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Prague", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Warsaw", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Budapest", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Belgrade", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Copenhagen", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Oslo", 60, "CET", "CEST", DstRule::EU },
    { "Europe/Stockholm", 60, "CET", "CEST", DstRule::EU },
    { "Africa/Lagos", 60, "WAT", nullptr, DstRule::None },
    { "Europe/Athens", 120, "EET", "EEST", DstRule::EU },
    { "Europe/Helsinki", 120, "EET", "EEST", DstRule::EU },
    { "Europe/Bucharest", 120, "EET", "EEST", DstRule::EU },
    { "Europe/Sofia", 120, "EET", "EEST", DstRule::EU },
    { "Europe/Kyiv", 120, "EET", "EEST", DstRule::EU },
    { "Africa/Johannesburg", 120, "SAST", nullptr, DstRule::None },
    { "Europe/Istanbul", 180, "+03", nullptr, DstRule::None },
    { "Europe/Moscow", 180, "MSK", nullptr, DstRule::None },
    { "Asia/Riyadh", 180, "+03", nullptr, DstRule::None },
    { "Africa/Nairobi", 180, "EAT", nullptr, DstRule::None },
    { "Asia/Dubai", 240, "+04", nullptr, DstRule::None },
    { "Asia/Karachi", 300, "PKT", nullptr, DstRule::None },
    { "Asia/Kolkata", 330, "IST", nullptr, DstRule::None },
    { "Asia/Bangkok", 420, "+07", nullptr, DstRule::None },
    { "Asia/Jakarta", 420, "WIB", nullptr, DstRule::None },
    { "Asia/Shanghai", 480, "CST", nullptr, DstRule::None },
    { "Asia/Hong_Kong", 480, "HKT", nullptr, DstRule::None },
    { "Asia/Taipei", 480, "CST", nullptr, DstRule::None },
    { "Asia/Singapore", 480, "+08", nullptr, DstRule::None },
    { "Asia/Manila", 480, "PST", nullptr, DstRule::None },
    { "Australia/Perth", 480, "AWST", nullptr, DstRule::None },
    { "Asia/Seoul", 540, "KST", nullptr, DstRule::None },
    { "Asia/Tokyo", 540, "JST", nullptr, DstRule::None },
    { "Australia/Adelaide", 570, "ACST", "ACDT", DstRule::AU },
    { "Australia/Brisbane", 600, "AEST", nullptr, DstRule::None },
    { "Australia/Sydney", 600, "AEST", "AEDT", DstRule::AU },
    { "Australia/Melbourne", 600, "AEST", "AEDT", DstRule::AU },
    { "Pacific/Auckland", 720, "NZST", "NZDT", DstRule::NZ },
    { "America/Sao_Paulo", -180, "-03", nullptr, DstRule::None },
    { "America/Argentina/Buenos_Aires", -180, "-03", nullptr, DstRule::None },
    { "America/Montevideo", -180, "-03", nullptr, DstRule::None },
    { "America/Halifax", -240, "AST", "ADT", DstRule::US },
    { "America/Caracas", -240, "-04", nullptr, DstRule::None },
    { "America/New_York", -300, "EST", "EDT", DstRule::US },
    { "America/Toronto", -300, "EST", "EDT", DstRule::US },
    { "America/Bogota", -300, "-05", nullptr, DstRule::None },
    { "America/Lima", -300, "-05", nullptr, DstRule::None },
    { "America/Chicago", -360, "CST", "CDT", DstRule::US },
    { "America/Mexico_City", -360, "CST", nullptr, DstRule::None },
    { "America/Denver", -420, "MST", "MDT", DstRule::US },
    { "America/Phoenix", -420, "MST", nullptr, DstRule::None },
    { "America/Los_Angeles", -480, "PST", "PDT", DstRule::US },
    { "America/Anchorage", -540, "AKST", "AKDT", DstRule::US },
    { "Pacific/Honolulu", -600, "HST", nullptr, DstRule::None },
};
constexpr uint32_t kZoneCount = sizeof kZones / sizeof kZones[0];

bool same(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

// Day of the month of the n-th Sunday (n >= 1), or of the last one (n = 0)
uint32_t sunday(int32_t y, uint32_t m, uint32_t n) {
    if (n == 0) {
        const uint32_t last = DaysInMonth(y, m);
        return last - (Weekday(y, m, last) + 1) % 7;
    }
    const uint32_t first = 1 + (6 - Weekday(y, m, 1)) % 7;
    return first + 7 * (n - 1);
}

// A local wall-clock time, at `offset_min`, in UTC seconds
int64_t at(int32_t y, uint32_t m, uint32_t d, uint32_t hour, int32_t offset_min) {
    return DaysFromCivil(y, m, d) * 86400 + (int64_t)hour * 3600 - (int64_t)offset_min * 60;
}

}  // namespace

uint32_t ZoneCount() { return kZoneCount; }
const Zone& ZoneAt(uint32_t i) { return kZones[i < kZoneCount ? i : 0]; }

int32_t FindZone(const char* name) {
    if (!name) return -1;
    for (uint32_t i = 0; i < kZoneCount; ++i)
        if (same(kZones[i].name, name)) return (int32_t)i;
    return -1;
}

namespace {
// A country's zone (ISO 3166 code, as Team Cymru gives the public address's).
// A country without a zone of its own takes the table's zone with its offset
// and rules nearest to it. `several`: the country spans more than one zone,
// and this is its most populous one.
struct CountryZone { char cc[3]; const char* zone; bool several; };
const CountryZone kCountries[] = {
    {"GB", "Europe/London", false}, {"IE", "Europe/Dublin", false}, {"PT", "Europe/Lisbon", true},
    {"ES", "Europe/Madrid", true}, {"AD", "Europe/Madrid", false}, {"FR", "Europe/Paris", false},
    {"MC", "Europe/Paris", false}, {"BE", "Europe/Brussels", false}, {"LU", "Europe/Brussels", false},
    {"NL", "Europe/Amsterdam", false}, {"DE", "Europe/Berlin", false}, {"CH", "Europe/Zurich", false},
    {"LI", "Europe/Zurich", false}, {"IT", "Europe/Rome", false}, {"SM", "Europe/Rome", false},
    {"VA", "Europe/Rome", false}, {"MT", "Europe/Rome", false}, {"AT", "Europe/Vienna", false},
    {"SI", "Europe/Vienna", false}, {"CZ", "Europe/Prague", false}, {"SK", "Europe/Prague", false},
    {"PL", "Europe/Warsaw", false}, {"HU", "Europe/Budapest", false}, {"RS", "Europe/Belgrade", false},
    {"HR", "Europe/Belgrade", false}, {"BA", "Europe/Belgrade", false}, {"ME", "Europe/Belgrade", false},
    {"MK", "Europe/Belgrade", false}, {"AL", "Europe/Belgrade", false}, {"DK", "Europe/Copenhagen", false},
    {"NO", "Europe/Oslo", false}, {"SE", "Europe/Stockholm", false}, {"NG", "Africa/Lagos", false},
    {"GR", "Europe/Athens", false}, {"CY", "Europe/Athens", false}, {"FI", "Europe/Helsinki", false},
    {"EE", "Europe/Helsinki", false}, {"LV", "Europe/Helsinki", false}, {"LT", "Europe/Helsinki", false},
    {"RO", "Europe/Bucharest", false}, {"MD", "Europe/Bucharest", false}, {"BG", "Europe/Sofia", false},
    {"UA", "Europe/Kyiv", false}, {"ZA", "Africa/Johannesburg", false}, {"TR", "Europe/Istanbul", false},
    {"RU", "Europe/Moscow", true}, {"BY", "Europe/Moscow", false}, {"SA", "Asia/Riyadh", false},
    {"QA", "Asia/Riyadh", false}, {"KW", "Asia/Riyadh", false}, {"BH", "Asia/Riyadh", false},
    {"KE", "Africa/Nairobi", false}, {"AE", "Asia/Dubai", false}, {"OM", "Asia/Dubai", false},
    {"PK", "Asia/Karachi", false}, {"IN", "Asia/Kolkata", false}, {"TH", "Asia/Bangkok", false},
    {"VN", "Asia/Bangkok", false}, {"ID", "Asia/Jakarta", true}, {"CN", "Asia/Shanghai", false},
    {"HK", "Asia/Hong_Kong", false}, {"MO", "Asia/Hong_Kong", false}, {"TW", "Asia/Taipei", false},
    {"SG", "Asia/Singapore", false}, {"MY", "Asia/Singapore", false}, {"PH", "Asia/Manila", false},
    {"KR", "Asia/Seoul", false}, {"JP", "Asia/Tokyo", false}, {"AU", "Australia/Sydney", true},
    {"NZ", "Pacific/Auckland", false}, {"BR", "America/Sao_Paulo", true}, {"AR", "America/Argentina/Buenos_Aires", false},
    {"UY", "America/Montevideo", false}, {"VE", "America/Caracas", false}, {"US", "America/New_York", true},
    {"CA", "America/Toronto", true}, {"CO", "America/Bogota", false}, {"EC", "America/Bogota", false},
    {"PE", "America/Lima", false}, {"MX", "America/Mexico_City", true},
};
}  // namespace

int32_t ZoneForCountry(const char* cc, bool* several) {
    if (several) *several = false;
    if (!cc || !cc[0] || !cc[1]) return -1;
    const char a = (char)(cc[0] & ~0x20), b = (char)(cc[1] & ~0x20);     // upper case
    for (const auto& c : kCountries)
        if (c.cc[0] == a && c.cc[1] == b) {
            if (several) *several = c.several;
            return FindZone(c.zone);
        }
    return -1;
}

// Howard Hinnant's days_from_civil
int64_t DaysFromCivil(int32_t y, uint32_t m, uint32_t d) {
    y -= m <= 2;
    const int32_t era = (y >= 0 ? y : y - 399) / 400;
    const uint32_t yoe = (uint32_t)(y - era * 400);
    const uint32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const uint32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

void CivilFromDays(int64_t z, int32_t& y, uint32_t& m, uint32_t& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const uint32_t doe = (uint32_t)(z - era * 146097);
    const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const uint32_t mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = (int32_t)(yoe + era * 400) + (m <= 2);
}

int64_t ToUnix(const Civil& c) {
    return DaysFromCivil(c.year, c.month, c.day) * 86400 + c.hour * 3600 + c.minute * 60 + c.second;
}

void FromUnix(int64_t s, Civil& out) {
    int64_t days = s / 86400;
    int64_t rest = s % 86400;
    if (rest < 0) { rest += 86400; --days; }
    int32_t y;
    uint32_t m, d;
    CivilFromDays(days, y, m, d);
    out.year = (uint16_t)y;
    out.month = (uint8_t)m;
    out.day = (uint8_t)d;
    out.hour = (uint8_t)(rest / 3600);
    out.minute = (uint8_t)(rest / 60 % 60);
    out.second = (uint8_t)(rest % 60);
}

bool IsLeap(int32_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

uint32_t DaysInMonth(int32_t y, uint32_t m) {
    static const uint8_t kDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m < 1 || m > 12) return 0;
    return m == 2 && IsLeap(y) ? 29 : kDays[m - 1];
}

uint32_t Weekday(int32_t y, uint32_t m, uint32_t d) {
    // 1970-01-01 was a Thursday (3, counting from Monday)
    const int64_t days = DaysFromCivil(y, m, d);
    return (uint32_t)(((days % 7) + 7 + 3) % 7);
}

bool InSummerTime(int64_t t, const Zone& z) {
    if (!z.dst_abbr || z.rule == DstRule::None) return false;
    Civil c;
    FromUnix(t + z.offset_min * 60, c);       // the year as seen there
    const int32_t y = c.year;
    switch (z.rule) {
        case DstRule::EU:
            return t >= at(y, 3, sunday(y, 3, 0), 1, 0) && t < at(y, 10, sunday(y, 10, 0), 1, 0);
        case DstRule::US:
            return t >= at(y, 3, sunday(y, 3, 2), 2, z.offset_min) && t < at(y, 11, sunday(y, 11, 1), 2, z.offset_min + 60);
        case DstRule::AU:       // southern: from October to April of the next year
            return t >= at(y, 10, sunday(y, 10, 1), 2, z.offset_min) || t < at(y, 4, sunday(y, 4, 1), 3, z.offset_min + 60);
        case DstRule::NZ:
            return t >= at(y, 9, sunday(y, 9, 0), 2, z.offset_min) || t < at(y, 4, sunday(y, 4, 1), 3, z.offset_min + 60);
        case DstRule::None:
            break;
    }
    return false;
}

Local ToLocal(const Civil& utc, const Zone& z) {
    Local out;
    const int64_t t = ToUnix(utc);
    out.dst = InSummerTime(t, z);
    out.offset_min = z.offset_min + (out.dst ? 60 : 0);
    out.abbr = out.dst ? z.dst_abbr : z.abbr;
    FromUnix(t + (int64_t)out.offset_min * 60, out.time);
    return out;
}

void FormatOffset(int32_t offset_min, char* out, uint32_t size) {
    if (!out || size == 0) return;
    uint32_t p = 0;
    const auto put = [&](char ch) { if (p + 1 < size) out[p++] = ch; };
    put('U'); put('T'); put('C');
    if (offset_min != 0) {
        put(offset_min < 0 ? '-' : '+');
        const uint32_t v = (uint32_t)(offset_min < 0 ? -offset_min : offset_min);
        put((char)('0' + v / 60 / 10)); put((char)('0' + v / 60 % 10));
        put(':');
        put((char)('0' + v % 60 / 10)); put((char)('0' + v % 60 % 10));
    }
    out[p] = 0;
}

}}}  // namespace kos::kernel::tz
