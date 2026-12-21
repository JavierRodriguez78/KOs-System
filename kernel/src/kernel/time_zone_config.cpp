// The zone the desktop's clocks show. See include/kernel/time_zone_config.hpp.
#include <kernel/time_zone_config.hpp>
#include <fs/filesystem.hpp>
#include <lib/stdio.hpp>

namespace kos { namespace kernel { namespace tz {

namespace {

constexpr const char* kPath = "/etc/TIME.CFG";
volatile uint32_t g_zone = 0;
volatile uint32_t g_loaded = 0;

bool starts(const char* s, const char* p) {
    while (*p) if (*s++ != *p++) return false;
    return true;
}

void load() {
    if (__atomic_load_n(&g_loaded, __ATOMIC_ACQUIRE) || !kos::fs::g_fs_ptr) return;
    char buf[257];
    const int32_t n = kos::fs::g_fs_ptr->ReadFile((const int8_t*)kPath, (uint8_t*)buf, sizeof buf - 1);
    __atomic_store_n(&g_loaded, 1u, __ATOMIC_RELEASE);
    if (n <= 0) return;
    buf[n] = 0;
    // Lines of key=value; '#' starts a comment
    for (char* line = buf; *line;) {
        char* end = line;
        while (*end && *end != '\n' && *end != '\r') ++end;
        const char keep = *end;
        *end = 0;
        while (*line == ' ' || *line == '\t') ++line;
        if (starts(line, "zone=")) {
            char* v = line + 5;
            char* e = v;
            while (*e && *e != ' ' && *e != '\t' && *e != '#') ++e;
            *e = 0;
            const int32_t i = FindZone(v);
            if (i >= 0) __atomic_store_n(&g_zone, (uint32_t)i, __ATOMIC_RELEASE);
        }
        if (!keep) break;
        line = end + 1;
    }
}

}  // namespace

uint32_t CurrentZone() {
    load();
    return __atomic_load_n(&g_zone, __ATOMIC_ACQUIRE);
}

bool SetZone(uint32_t index) {
    if (index >= ZoneCount()) return false;
    load();
    __atomic_store_n(&g_zone, index, __ATOMIC_RELEASE);
    if (!kos::fs::g_fs_ptr) return false;
    char text[96];
    const int n = kos::sys::snprintf(text, sizeof text, "# The desktop's time zone (kernel/docs/date_time.md)\nzone=%s\n",
                                     ZoneAt(index).name);
    return n > 0 && kos::fs::g_fs_ptr->WriteFileMode((const int8_t*)kPath, (const uint8_t*)text, (uint32_t)n, false) == n;
}

Local Now(Civil* utc) {
    Civil c;
    uint16_t y = 0;
    kos::sys::get_datetime(&y, &c.month, &c.day, &c.hour, &c.minute, &c.second);
    c.year = y;
    if (utc) *utc = c;
    if (y == 0) {           // no RTC answer: show it as it is
        Local l;
        l.time = c;
        return l;
    }
    return ToLocal(c, ZoneAt(CurrentZone()));
}

}}}  // namespace kos::kernel::tz
