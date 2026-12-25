#pragma once

// ipinfo's RDAP servers (#444, kernel/docs/ipinfo-tls.md): the registry of a
// domain's TLD and the RIR of an IPv4 address, from IANA's bootstrap files
// (RFC 9224) pinned in kernel/vendor/iana-rdap. No other server is chosen.

#include <common/types.hpp>
#include <kos/user_ipinfo.h>

namespace kos { namespace net { namespace rdap {

using kos::common::uint32_t;

// The server and the query for `domain` (example.com: its TLD's registry,
// path BASE/domain/example.com). False when its TLD has no RDAP server or
// the name does not fit.
bool ForDomain(const char* domain, kos_ipinfo_rdap_t& out);
// The same for an address, path BASE/ip/a.b.c.d: the RIR named by `registry`
// (Team Cymru's arin, ripencc, apnic, lacnic, afrinic: per prefix), else the
// RIR of its /8 in IANA's bootstrap. A RIR redirects queries about space it
// does not hold, to a server ipinfo may not ask: the prefix's RIR avoids that.
bool ForAddress(uint32_t ip, const char* registry, kos_ipinfo_rdap_t& out);

}}}
