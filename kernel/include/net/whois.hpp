#pragma once

// Reading WHOIS answers (RFC 3912) for ipinfo (#444): which server to ask
// next, the question each server expects, and the fields of the answer.
// No I/O here: kernel/src/net/ipinfo.cpp asks, and the host tests feed
// recorded answers (tests/net).

#include <common/types.hpp>
#include <kos/user_ipinfo.h>

namespace kos { namespace net { namespace whois {

using kos::common::uint32_t;

// The value of the first "key: value" line whose key is one of `keys`,
// tried in order (keys compared without case, lines may be indented, empty
// values skipped). Bytes outside printable ASCII become '?'.
bool Find(const char* text, uint32_t len, const char* const* keys, uint32_t key_count,
          char* out, uint32_t size);

// The server an answer refers to for the next question: IANA's "refer:" or
// "whois:", a registry's "Registrar WHOIS Server:", a registry's
// "ReferralServer: whois://host". Only host names (no other scheme).
// `domain`: the answer is about a domain (else about a network).
bool Referral(const char* text, uint32_t len, bool domain, char* host, uint32_t size);

// The answer says the server has no such record
bool NotFound(const char* text, uint32_t len);

// Fills the fields of `w` that are still empty
void ReadDomain(const char* text, uint32_t len, kos_ipinfo_whois_t& w);
void ReadNetwork(const char* text, uint32_t len, kos_ipinfo_whois_t& w);

// The regional registry's server for Team Cymru's registry name ("arin",
// "ripencc", "apnic", "lacnic", "afrinic"), or nullptr
const char* RegistryServer(const char* registry);

// The question for `server` about the network of `ip`, CRLF included: ARIN
// takes "n + ADDRESS" (the network and its organisation), the RIPE-like
// servers "-r ADDRESS" (no personal data), the others the bare address
void NetworkQuery(const char* server, uint32_t ip, char* out, uint32_t size);
// "NAME\r\n"
void DomainQuery(const char* name, char* out, uint32_t size);

}}}
