#pragma once

// The report of `ipinfo HOST|IP` (kos/user_ipinfo.h): which addresses a name
// has, where they are registered and by whom, and the zone that holds the
// name, from DNS questions, then WHOIS (#444): who registered the domain and
// the network. The questions are asked through `Query` and `Whois`, so the
// logic runs on the host with recorded answers (tests/net).

#include <common/types.hpp>
#include <kos/user_ipinfo.h>

namespace kos { namespace net { namespace ipinfo {

using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::int32_t;

// Asks `name` for records of `qtype` and writes the whole response to out.
// Returns its length (0 when nothing answered) and the question's id.
using Query = uint32_t (*)(void* ctx, const char* name, uint16_t qtype, uint16_t* id, uint8_t* out, uint32_t cap);
// Milliseconds from any start
using Clock = uint32_t (*)();
// The name of a country ("Spain" for "ES"), or nullptr
using CountryName = const char* (*)(const char* cc);

// Sends `query` (CRLF included) to port 43 of `server` (RFC 3912) and writes
// the answer to out: its length, or a negative KOS_SC_E_* when none came
using Whois = int32_t (*)(void* ctx, uint32_t server, const char* query, uint8_t* out, uint32_t cap,
                          uint32_t timeout_ms);

struct Asker {
    Query query;
    void* ctx;
    Clock clock;
    CountryName country;
    uint32_t budget_ms;      // no DNS question starts after this long
    // WHOIS, after the DNS questions; none without `whois`
    Whois whois = nullptr;
    uint8_t* whois_buffer = nullptr;   // one answer at a time
    uint32_t whois_capacity = 0;
    uint32_t whois_budget_ms = 0;      // no exchange starts after this long
    // RDAP (#444): choose and resolve the servers the applet may ask
    bool rdap = false;
};

// True when `target` is a dotted quad or a valid host name (the report is
// then filled, whatever the network answered); false for anything else.
bool Valid(const char* target);
void Collect(const char* target, const Asker& asker, kos_ipinfo_t& out);

// For the launcher: private, loopback, link-local, CGNAT, multicast, reserved
bool IsPrivate(uint32_t ip);

}}}
