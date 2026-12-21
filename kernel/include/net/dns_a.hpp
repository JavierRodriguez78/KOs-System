#pragma once
#include <common/types.hpp>
namespace kos::net::dns_a {
using namespace kos::common;

struct Name { char text[254]; };
enum class Result { Ignore, Address, NxDomain, Truncated, NoAddress, FollowAlias, Invalid };
constexpr unsigned MaxAliasHops = 4;
struct Alias { Name name; unsigned hops; };

// ASCII host labels only, canonicalized without the optional final dot.
inline bool Normalize(const char* input, uint32_t len, Name& out) {
    if (!len || len > 254) return false;
    if (input[len-1] == '.') --len;
    if (!len || len > 253) return false;
    uint32_t label = 0;
    for (uint32_t i = 0; i < len; ++i) {
        char c = input[i];
        if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
        if (c == '.') {
            if (!label || input[i-1] == '-') return false;
            label = 0;
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')
                || (!label && c == '-') || ++label > 63) return false;
        }
        out.text[i] = c;
    }
    if (!label || input[len-1] == '-') return false;
    out.text[len] = 0;
    return true;
}

inline bool Same(const Name& a, const Name& b) {
    for (unsigned i = 0; i < sizeof(a.text); ++i) {
        if (a.text[i] != b.text[i]) return false;
        if (!a.text[i]) return true;
    }
    return false;
}

inline uint16_t Read16(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }

inline bool Decode(const uint8_t* m, uint32_t n, uint32_t& next, Name& out) {
    uint32_t p = next, used = 0, jumps = 0;
    bool indirect = false;
    while (p < n) {
        const auto count = m[p++];
        if (!count) {
            if (!indirect) next = p;
            return Normalize(out.text, used, out);
        }
        if ((count & 0xC0u) == 0xC0u) {
            if (p >= n || ++jumps > 16) return false;
            const uint32_t target = (uint32_t(count & 63u) << 8) | m[p++];
            if (target < 12 || target >= p - 2) return false;
            if (!indirect) next = p;
            indirect = true;
            p = target;
            continue;
        }
        if (count > 63 || count > n - p || used + (used ? 1u : 0u) + count > 253u) return false;
        if (used) out.text[used++] = '.';
        for (unsigned i = 0; i < count; ++i) {
            const auto c = m[p++];
            if (c == '.') return false;
            out.text[used++] = char(c);
        }
    }
    return false;
}

inline Result Parse(const uint8_t* m, uint32_t n, uint16_t id,
                    const Name& query, uint32_t& address, Alias& follow,
                    unsigned hop_budget = MaxAliasHops) {
    if (n < 12 || n > 512 || Read16(m) != id || Read16(m + 4) != 1) return Result::Ignore;
    const auto flags = Read16(m + 2);
    if ((flags & 0xf800u) != 0x8000u) return Result::Ignore;
    uint32_t first = 12;
    Name owner{};
    if (!Decode(m, n, first, owner) || n - first < 4 || !Same(owner, query) ||
        Read16(m + first) != 1 || Read16(m + first + 2) != 1) return Result::Ignore;
    if (flags & 0x0200u) return Result::Truncated;
    if ((flags & 15u) == 3) return Result::NxDomain;
    if (flags & 15u) return Result::Invalid;
    first += 4;
    const auto answers = Read16(m + 6);
    if (answers > 24) return Result::Invalid;
    Name target = query;
    if (hop_budget > MaxAliasHops) hop_budget = MaxAliasHops;
    for (unsigned depth = 0; depth <= hop_budget; ++depth) {
        uint32_t pos = first, candidate = 0;
        bool has_a = false, alias = false;
        Name next{};
        for (unsigned i = 0; i < answers; ++i) {
            // Records for other names cannot supply data for this link in the chain.
            if (!Decode(m, n, pos, owner) || n - pos < 10) return Result::Invalid;
            const auto type = Read16(m + pos), cls = Read16(m + pos + 2);
            const auto len = Read16(m + pos + 8);
            pos += 10;
            if (len > n - pos) return Result::Invalid;
            if (cls == 1 && Same(owner, target)) {
                if (type == 1) {
                    if (len != 4) return Result::Invalid;
                    if (!has_a) candidate = (uint32_t(m[pos]) << 24) | (uint32_t(m[pos+1]) << 16)
                                          | (uint32_t(m[pos+2]) << 8) | m[pos+3];
                    has_a = true;
                } else if (type == 5) {
                    uint32_t end = pos;
                    Name value{};
                    if (!Decode(m, n, end, value) || end != pos + len ||
                        (alias && !Same(next, value))) return Result::Invalid;
                    alias = true;
                    next = value;
                }
            }
            pos += len;
        }
        if (has_a && alias) return Result::Invalid;
        if (has_a) { address = candidate; return Result::Address; }
        if (!alias) {
            if (!depth) return Result::NoAddress;
            follow = {target, depth};
            return Result::FollowAlias;
        }
        if (depth == hop_budget || Same(target, next)) return Result::Invalid;
        target = next;
    }
    return Result::Invalid;
}
}
