// Host tests of the desktop's time zones: cmake --build <build> --target time_tests
#include <kernel/time_zone.hpp>
#include <cstdio>
#include <cstring>

using namespace kos::kernel::tz;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static Civil civil(int y, int mo, int d, int h = 0, int mi = 0, int s = 0) {
    Civil c;
    c.year = (uint16_t)y; c.month = (uint8_t)mo; c.day = (uint8_t)d;
    c.hour = (uint8_t)h; c.minute = (uint8_t)mi; c.second = (uint8_t)s;
    return c;
}

static bool is(const Civil& c, int y, int mo, int d, int h, int mi, int s = 0) {
    return c.year == y && c.month == mo && c.day == d && c.hour == h && c.minute == mi && c.second == s;
}

static const Zone& zone(const char* name) {
    const int32_t i = FindZone(name);
    CHECK(i >= 0);
    return ZoneAt(i < 0 ? 0 : (uint32_t)i);
}

static void calendar() {
    CHECK(DaysFromCivil(1970, 1, 1) == 0);
    CHECK(DaysFromCivil(2000, 3, 1) == 11017);
    CHECK(ToUnix(civil(2026, 12, 21, 17, 30, 5)) == 1797874205);
    // Every day from 1900 to 2200 and back
    int64_t days = DaysFromCivil(1900, 1, 1);
    uint32_t wd = Weekday(1900, 1, 1);
    CHECK(wd == 0);                                     // 1900-01-01 was a Monday
    for (int y = 1900; y < 2200; ++y)
        for (uint32_t m = 1; m <= 12; ++m)
            for (uint32_t d = 1; d <= DaysInMonth(y, m); ++d) {
                int32_t yy; uint32_t mm, dd;
                CivilFromDays(days, yy, mm, dd);
                if (yy != y || mm != m || dd != d || DaysFromCivil(y, m, d) != days || Weekday(y, m, d) != wd) {
                    CHECK(false);
                    return;
                }
                ++days;
                wd = (wd + 1) % 7;
            }
    CHECK(DaysInMonth(2024, 2) == 29 && DaysInMonth(2026, 2) == 28 && DaysInMonth(1900, 2) == 28 && DaysInMonth(2000, 2) == 29);
    CHECK(DaysInMonth(2026, 4) == 30 && DaysInMonth(2026, 0) == 0 && DaysInMonth(2026, 13) == 0);
    CHECK(Weekday(2026, 12, 21) == 0);                  // a Monday
    Civil c;
    FromUnix(-1, c);
    CHECK(is(c, 1969, 12, 31, 23, 59, 59));
}

static void europe() {
    const Zone& m = zone("Europe/Madrid");
    Local l = ToLocal(civil(2026, 12, 21, 17, 30), m);
    CHECK(is(l.time, 2026, 12, 21, 18, 30) && !l.dst && l.offset_min == 60 && !std::strcmp(l.abbr, "CET"));
    // 29 March 2026: 02:00 CET becomes 03:00 CEST, at 01:00 UTC
    l = ToLocal(civil(2026, 3, 29, 0, 59, 59), m);
    CHECK(is(l.time, 2026, 3, 29, 1, 59, 59) && !l.dst);
    l = ToLocal(civil(2026, 3, 29, 1, 0, 0), m);
    CHECK(is(l.time, 2026, 3, 29, 3, 0, 0) && l.dst && !std::strcmp(l.abbr, "CEST") && l.offset_min == 120);
    // 25 October 2026: 03:00 CEST becomes 02:00 CET
    l = ToLocal(civil(2026, 10, 25, 0, 59, 59), m);
    CHECK(is(l.time, 2026, 10, 25, 2, 59, 59) && l.dst);
    l = ToLocal(civil(2026, 10, 25, 1, 0, 0), m);
    CHECK(is(l.time, 2026, 10, 25, 2, 0, 0) && !l.dst);
    // London, the same instant
    l = ToLocal(civil(2026, 3, 29, 1, 0, 0), zone("Europe/London"));
    CHECK(is(l.time, 2026, 3, 29, 2, 0, 0) && !std::strcmp(l.abbr, "BST"));
    l = ToLocal(civil(2026, 7, 1, 12, 0), zone("Atlantic/Canary"));
    CHECK(is(l.time, 2026, 7, 1, 13, 0) && !std::strcmp(l.abbr, "WEST"));
    // Across a new year
    l = ToLocal(civil(2026, 12, 31, 23, 30), m);
    CHECK(is(l.time, 2027, 1, 1, 0, 30));
}

static void america() {
    const Zone& ny = zone("America/New_York");
    // 8 March 2026: 02:00 EST becomes 03:00 EDT, at 07:00 UTC
    Local l = ToLocal(civil(2026, 3, 8, 6, 59, 59), ny);
    CHECK(is(l.time, 2026, 3, 8, 1, 59, 59) && !l.dst);
    l = ToLocal(civil(2026, 3, 8, 7, 0, 0), ny);
    CHECK(is(l.time, 2026, 3, 8, 3, 0, 0) && l.dst && !std::strcmp(l.abbr, "EDT"));
    // 1 November 2026: 02:00 EDT becomes 01:00 EST, at 06:00 UTC
    l = ToLocal(civil(2026, 11, 1, 5, 59, 59), ny);
    CHECK(is(l.time, 2026, 11, 1, 1, 59, 59) && l.dst);
    l = ToLocal(civil(2026, 11, 1, 6, 0, 0), ny);
    CHECK(is(l.time, 2026, 11, 1, 1, 0, 0) && !l.dst && !std::strcmp(l.abbr, "EST"));
    l = ToLocal(civil(2026, 7, 4, 12, 0), zone("America/Los_Angeles"));
    CHECK(is(l.time, 2026, 7, 4, 5, 0) && !std::strcmp(l.abbr, "PDT"));
    l = ToLocal(civil(2026, 7, 4, 12, 0), zone("America/Mexico_City"));
    CHECK(is(l.time, 2026, 7, 4, 6, 0) && !l.dst);
    // Before the epoch's day boundary
    l = ToLocal(civil(1970, 1, 1, 2, 0), ny);
    CHECK(is(l.time, 1969, 12, 31, 21, 0));
}

static void south_and_east() {
    const Zone& s = zone("Australia/Sydney");
    // 5 April 2026: 03:00 AEDT becomes 02:00 AEST, at 16:00 UTC the day before
    Local l = ToLocal(civil(2026, 4, 4, 15, 59, 59), s);
    CHECK(is(l.time, 2026, 4, 5, 2, 59, 59) && l.dst && !std::strcmp(l.abbr, "AEDT"));
    l = ToLocal(civil(2026, 4, 4, 16, 0, 0), s);
    CHECK(is(l.time, 2026, 4, 5, 2, 0, 0) && !l.dst);
    // 4 October 2026: 02:00 AEST becomes 03:00 AEDT, at 16:00 UTC the day before
    l = ToLocal(civil(2026, 10, 3, 15, 59, 59), s);
    CHECK(is(l.time, 2026, 10, 4, 1, 59, 59) && !l.dst);
    l = ToLocal(civil(2026, 10, 3, 16, 0, 0), s);
    CHECK(is(l.time, 2026, 10, 4, 3, 0, 0) && l.dst);
    l = ToLocal(civil(2026, 1, 15, 0, 0), s);
    CHECK(l.dst && l.offset_min == 660);
    // Auckland: 27 September 2026, 02:00 NZST becomes 03:00 NZDT, at 14:00 UTC the day before
    const Zone& a = zone("Pacific/Auckland");
    l = ToLocal(civil(2026, 9, 26, 13, 59, 59), a);
    CHECK(is(l.time, 2026, 9, 27, 1, 59, 59) && !l.dst);
    l = ToLocal(civil(2026, 9, 26, 14, 0, 0), a);
    CHECK(is(l.time, 2026, 9, 27, 3, 0, 0) && l.dst && !std::strcmp(l.abbr, "NZDT"));
    l = ToLocal(civil(2026, 12, 21, 20, 0), zone("Asia/Kolkata"));
    CHECK(is(l.time, 2026, 12, 22, 1, 30) && l.offset_min == 330);
    l = ToLocal(civil(2026, 6, 1, 0, 0), zone("UTC"));
    CHECK(is(l.time, 2026, 6, 1, 0, 0) && !std::strcmp(l.abbr, "UTC") && l.offset_min == 0);
}

static void names() {
    CHECK(ZoneCount() > 20 && !std::strcmp(ZoneAt(0).name, "UTC"));
    CHECK(FindZone("Europe/Nowhere") == -1 && FindZone(nullptr) == -1 && FindZone("") == -1);
    CHECK(!std::strcmp(ZoneAt(9999).name, "UTC"));
    for (uint32_t i = 0; i < ZoneCount(); ++i) {
        CHECK(FindZone(ZoneAt(i).name) == (int32_t)i);
        CHECK((ZoneAt(i).dst_abbr == nullptr) == (ZoneAt(i).rule == DstRule::None));
    }
    char b[16];
    FormatOffset(0, b, sizeof b); CHECK(!std::strcmp(b, "UTC"));
    FormatOffset(60, b, sizeof b); CHECK(!std::strcmp(b, "UTC+01:00"));
    FormatOffset(-210, b, sizeof b); CHECK(!std::strcmp(b, "UTC-03:30"));
    FormatOffset(330, b, 6); CHECK(!std::strcmp(b, "UTC+0"));
}

// The public address's country, when the host gives no zone
static void countries() {
    bool several = true;
    CHECK(ZoneForCountry("ES", &several) == FindZone("Europe/Madrid") && several);   // and the Canaries
    CHECK(ZoneForCountry("nl", &several) == FindZone("Europe/Amsterdam") && !several);
    CHECK(ZoneForCountry("US", &several) == FindZone("America/New_York") && several);
    CHECK(ZoneForCountry("JP") == FindZone("Asia/Tokyo"));
    CHECK(ZoneForCountry("LU") == FindZone("Europe/Brussels"));
    CHECK(ZoneForCountry("ZZ") == -1 && ZoneForCountry("") == -1 && ZoneForCountry(nullptr) == -1 &&
          ZoneForCountry("E") == -1);
    // Every country names a zone of the table
    static const char* const all[] = {"GB","IE","PT","ES","AD","FR","MC","BE","LU","NL","DE","CH","LI","IT","SM",
        "VA","MT","AT","SI","CZ","SK","PL","HU","RS","HR","BA","ME","MK","AL","DK","NO","SE","NG","GR","CY","FI",
        "EE","LV","LT","RO","MD","BG","UA","ZA","TR","RU","BY","SA","QA","KW","BH","KE","AE","OM","PK","IN","TH",
        "VN","ID","CN","HK","MO","TW","SG","MY","PH","KR","JP","AU","NZ","BR","AR","UY","VE","US","CA","CO","EC",
        "PE","MX"};
    for (const char* cc : all) CHECK(ZoneForCountry(cc) > 0);
}

int main() {
    countries();
    calendar();
    europe();
    america();
    south_and_east();
    names();
    std::printf("time zones: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
