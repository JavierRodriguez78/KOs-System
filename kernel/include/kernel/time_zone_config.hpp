// The zone the desktop's clocks show, kept in /etc/TIME.CFG as
// `zone=Europe/Madrid` (time_zone.hpp has the zones). UTC without the file,
// or with a zone not in the table. kernel/docs/date_time.md.
#ifndef KOS_KERNEL_TIME_ZONE_CONFIG_HPP
#define KOS_KERNEL_TIME_ZONE_CONFIG_HPP

#include <kernel/time_zone.hpp>

namespace kos { namespace kernel { namespace tz {

// The chosen zone's index. Read from the file the first time the disk is there
uint32_t CurrentZone();
// Chooses a zone and writes the file; false if it could not be written
// (the zone is used anyway until the next boot)
bool SetZone(uint32_t index);
// The RTC's time, which is UTC, and the local time in the chosen zone
Local Now(Civil* utc = nullptr);

}}}  // namespace kos::kernel::tz

#endif
