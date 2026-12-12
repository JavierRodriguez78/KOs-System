#pragma once

// Route map window: a world map with the hops of a traceroute, each placed at
// its country (see net::stack::GeoLookup), linked in order and listed with
// its round-trip time. Apps drive it through kos_routemap_* (lib/libc/net.h);
// the window itself is created on the window manager's thread.

#include <lib/libc/net.h>

namespace kos { namespace ui { namespace routemap {

// Start a new trace. Returns false when there is no graphical desktop.
bool Open(const char* host, uint32_t dst_ip);

// Record one hop (ip 0 when nothing answered).
void AddHop(uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status, const kos_geo_t* geo);

// The trace is over.
void Done(bool reached);

// Window manager tick: create or raise the window when a trace starts.
void Service();

}}}
