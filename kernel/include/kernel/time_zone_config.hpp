// The zone the desktop's clocks show (time_zone.hpp has the zones).
// kernel/docs/date_time.md.
//
// /etc/TIME.CFG keeps the choice: `zone=Europe/Madrid` (chosen in the Date
// and Time window), or `zone=auto`. Automatic, the default (no file, or a
// zone not in the table), detects the zone at boot:
//   1. the host's zone, which QEMU hands over as fw_cfg opt/kos/timezone
//      (Docker passes the host's; -fw_cfg name=opt/kos/timezone,string=...)
//   2. else the country of the public address (Team Cymru, asked by the
//      network service once the network is up)
//   3. else UTC
#ifndef KOS_KERNEL_TIME_ZONE_CONFIG_HPP
#define KOS_KERNEL_TIME_ZONE_CONFIG_HPP

#include <kernel/time_zone.hpp>

namespace kos { namespace kernel { namespace tz {

enum class ZoneSource : uint8_t {
    Utc,        // automatic, nothing detected (yet)
    Host,       // automatic: the host's zone
    Country,    // automatic: the public address's country
    Chosen,     // chosen in the window
};

// The zone in force: the chosen one, else the detected one
uint32_t CurrentZone();
ZoneSource CurrentSource();
bool IsAutomatic();
// The public address's country ("ES"), "" before the network answers; and
// whether that country spans several zones (its most populous one is used)
const char* DetectedCountry();
bool CountryApproximate();

// Chooses a zone and writes the file; false if it could not be written
// (the zone is used anyway until the next boot)
bool SetZone(uint32_t index);
// Goes back to detecting the zone, and writes `zone=auto`
bool SetAutomatic();

// At boot: the host's zone, if QEMU hands one over (fw_cfg opt/kos/timezone)
void DetectFromHost();
// The network service: the public address's country (ISO 3166, "ES")
void NoteCountry(const char* cc);

// The RTC's time, which is UTC, and the local time in the zone in force
Local Now(Civil* utc = nullptr);

}}}  // namespace kos::kernel::tz

#endif
