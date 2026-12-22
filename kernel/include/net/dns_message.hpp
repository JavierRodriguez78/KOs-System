#pragma once

// Reading DNS responses (RFC 1035): every record of every section, names
// with compression, and the record data `ipinfo` shows. Pure functions on a
// byte buffer: no network, no allocation (tests/net/test_dns_message.cpp).

#include <common/types.hpp>

namespace kos { namespace net { namespace dns {

using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;

enum : uint16_t {
    kTypeA = 1, kTypeNs = 2, kTypeCname = 5, kTypeSoa = 6, kTypePtr = 12,
    kTypeMx = 15, kTypeTxt = 16, kTypeCaa = 257,
};
enum : uint16_t { kRcodeOk = 0, kRcodeNxDomain = 3 };

enum class Section : uint8_t { Answer, Authority, Additional };

struct Record {
    Section section;
    uint16_t type, cls;
    uint32_t ttl;
    uint32_t owner;              // offset of the owner name
    uint32_t data, length;       // offset and length of the record data
};

// The header of a response to question `id`, checked. Fails for a query,
// another id, a malformed header or a question that does not parse.
struct Header {
    uint16_t id, flags, rcode;
    bool truncated;
    uint16_t questions, answers, authority, additional;
};
bool ReadHeader(const uint8_t* m, uint32_t len, uint16_t id, Header& out);

// Calls fn(record, ctx) for each record in order; stops early when fn returns
// false. Returns false when the message is malformed (records already given
// stay valid). Records of class IN only.
using RecordFn = bool (*)(const Record& r, void* ctx);
bool ForEach(const uint8_t* m, uint32_t len, RecordFn fn, void* ctx);

// The name at `pos`, as dotted text without the final dot ("" for the root).
// Follows compression pointers (at most 32, never forward loops). A name that
// does not fit in `size` is cut and ends with '+'. Returns false if malformed.
bool ReadName(const uint8_t* m, uint32_t len, uint32_t pos, char* out, uint32_t size);

// Record data. Each returns false if the record is malformed.
bool ReadA(const uint8_t* m, uint32_t len, const Record& r, uint32_t& ip);
// NS, CNAME, PTR: one name
bool ReadTarget(const uint8_t* m, uint32_t len, const Record& r, char* out, uint32_t size);
bool ReadMx(const uint8_t* m, uint32_t len, const Record& r, uint16_t& preference, char* out, uint32_t size);
struct Soa {
    uint32_t primary, contact;   // offsets of the two names
    uint32_t serial, refresh, retry, expire, minimum;
};
bool ReadSoa(const uint8_t* m, uint32_t len, const Record& r, Soa& out);
// The SOA's contact ("hostmaster.example.com") as an address
// ("hostmaster@example.com"); "\." in the first label is a dot of the user part
bool ContactEmail(const uint8_t* m, uint32_t len, uint32_t contact, char* out, uint32_t size);
// TXT: its strings joined (appended to out at *used, NUL kept)
bool AppendTxt(const uint8_t* m, uint32_t len, const Record& r, char* out, uint32_t size, uint32_t* used);
// CAA (RFC 8659): flags, tag, value
bool ReadCaa(const uint8_t* m, uint32_t len, const Record& r, uint8_t& flags, char* tag, uint32_t tag_size,
             char* value, uint32_t value_size);

// "d.c.b.a.in-addr.arpa" for a.b.c.d (out needs 30 bytes)
void ReverseName(uint32_t ip, char* out);

// Case-insensitive equality of two names, a final dot ignored
bool SameName(const char* a, const char* b);

}}}
