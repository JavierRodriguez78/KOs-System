// The zone the desktop's clocks show. See include/kernel/time_zone_config.hpp.
#include <kernel/time_zone_config.hpp>
#include <fs/filesystem.hpp>
#include <lib/stdio.hpp>
#include <console/logger.hpp>
#include <drivers/qemu/fw_cfg.hpp>

namespace kos { namespace kernel { namespace tz {

namespace {

constexpr const char* kPath = "/etc/TIME.CFG";
volatile int32_t g_chosen = -1;        // -1: automatic
volatile int32_t g_host = -1;          // detected zones, -1 until known
volatile int32_t g_country = -1;
volatile uint32_t g_approximate = 0;
volatile uint32_t g_loaded = 0;
char g_cc[3];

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
            // "auto", or a zone not in the table: detected
            const int32_t zone = FindZone(v);
            __atomic_store_n(&g_chosen, zone, __ATOMIC_RELEASE);
            if (zone >= 0) kos::console::Logger::LogKV("Time zone: chosen in /etc/TIME.CFG", v);
        }
        if (!keep) break;
        line = end + 1;
    }
}

bool write(const char* zone) {
    if (!kos::fs::g_fs_ptr) return false;
    char text[128];
    const int n = kos::sys::snprintf(text, sizeof text,
        "# The desktop's time zone (kernel/docs/date_time.md): a zone, or auto to detect it\nzone=%s\n", zone);
    return n > 0 && kos::fs::g_fs_ptr->WriteFileMode((const int8_t*)kPath, (const uint8_t*)text, (uint32_t)n, false) == n;
}

void log_detected(const char* how) {
    char line[96];
    kos::sys::snprintf(line, sizeof line, "%s (%s)", ZoneAt(CurrentZone()).name, how);
    kos::console::Logger::LogKV("Time zone", line);
}

}  // namespace

uint32_t CurrentZone() {
    load();
    const int32_t chosen = __atomic_load_n(&g_chosen, __ATOMIC_ACQUIRE);
    if (chosen >= 0) return (uint32_t)chosen;
    const int32_t host = __atomic_load_n(&g_host, __ATOMIC_ACQUIRE);
    if (host >= 0) return (uint32_t)host;
    const int32_t country = __atomic_load_n(&g_country, __ATOMIC_ACQUIRE);
    return country >= 0 ? (uint32_t)country : 0u;
}

ZoneSource CurrentSource() {
    load();
    if (__atomic_load_n(&g_chosen, __ATOMIC_ACQUIRE) >= 0) return ZoneSource::Chosen;
    if (__atomic_load_n(&g_host, __ATOMIC_ACQUIRE) >= 0) return ZoneSource::Host;
    if (__atomic_load_n(&g_country, __ATOMIC_ACQUIRE) >= 0) return ZoneSource::Country;
    return ZoneSource::Utc;
}

bool IsAutomatic() { return CurrentSource() != ZoneSource::Chosen; }

const char* DetectedCountry() { return g_cc; }

bool CountryApproximate() { return __atomic_load_n(&g_approximate, __ATOMIC_ACQUIRE) != 0; }

bool SetZone(uint32_t index) {
    if (index >= ZoneCount()) return false;
    load();
    __atomic_store_n(&g_chosen, (int32_t)index, __ATOMIC_RELEASE);
    return write(ZoneAt(index).name);
}

bool SetAutomatic() {
    load();
    __atomic_store_n(&g_chosen, -1, __ATOMIC_RELEASE);
    return write("auto");
}

void DetectFromHost() {
    char name[64];
    if (kos::drivers::qemu::FwCfgRead("opt/kos/timezone", name, sizeof name) <= 0) return;
    // A line, as /etc/timezone has it
    for (char* c = name; *c; ++c)
        if (*c == '\n' || *c == '\r' || *c == ' ') { *c = 0; break; }
    const int32_t zone = FindZone(name);
    if (zone < 0) {
        kos::console::Logger::LogKV("Time zone: the host's is not in the table", name);
        return;
    }
    __atomic_store_n(&g_host, zone, __ATOMIC_RELEASE);
    kos::console::Logger::LogKV("Time zone: the host's", name);
}

void NoteCountry(const char* cc) {
    bool several = false;
    const int32_t zone = ZoneForCountry(cc, &several);
    if (zone < 0 || (g_cc[0] == cc[0] && g_cc[1] == cc[1] && g_country == zone)) return;
    g_cc[0] = cc[0]; g_cc[1] = cc[1]; g_cc[2] = 0;
    __atomic_store_n(&g_approximate, several ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_country, zone, __ATOMIC_RELEASE);
    if (CurrentSource() == ZoneSource::Country) {
        char how[48];
        kos::sys::snprintf(how, sizeof how, "the public address is in %s%s", g_cc,
                           several ? ", which has several zones" : "");
        log_detected(how);
    }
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
