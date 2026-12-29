#pragma once
#include <common/types.hpp>

// The desktop's text clipboard (#334). Pure, so the host tests it: one text,
// owned by the user who copied it. Another user never reads it, and a
// sensitive text (serial numbers, UUIDs) is gone after kSensitiveMs.
namespace kos::ui::clipboard {
using namespace kos::common;

constexpr uint32_t kCapacity = 4096;
constexpr uint32_t kSensitiveMs = 60000;
constexpr uint32_t kNoOwner = 0xFFFFFFFFu;

struct Store {
    char text[kCapacity] = {};
    uint32_t length = 0;
    uint32_t owner = kNoOwner;
    bool sensitive = false;
    uint32_t at_ms = 0;

    void Wipe() {
        volatile char* p = text;
        for (uint32_t i = 0; i < kCapacity; ++i) p[i] = 0;
        length = 0; owner = kNoOwner; sensitive = false; at_ms = 0;
    }
    // Returns the bytes kept (the text is cut at kCapacity - 1). Without an
    // owner nothing is kept.
    uint32_t Set(const char* s, uint32_t n, uint32_t uid, bool secret, uint32_t now_ms) {
        Wipe();
        if (uid == kNoOwner || !s) return 0;
        if (n > kCapacity - 1) n = kCapacity - 1;
        for (uint32_t i = 0; i < n; ++i) text[i] = s[i];
        length = n; owner = uid; sensitive = secret; at_ms = now_ms;
        return n;
    }
    bool Expired(uint32_t now_ms) const { return sensitive && now_ms - at_ms >= kSensitiveMs; }
    // Copies the text for `uid` (NUL-terminated) and returns its length; 0
    // for another user, an empty clipboard or an expired sensitive text,
    // which is then wiped.
    uint32_t Get(char* out, uint32_t cap, uint32_t uid, uint32_t now_ms) {
        if (cap) out[0] = 0;
        if (Expired(now_ms)) { Wipe(); return 0; }
        if (!length || uid == kNoOwner || uid != owner || !cap) return 0;
        const uint32_t n = length < cap - 1 ? length : cap - 1;
        for (uint32_t i = 0; i < n; ++i) out[i] = text[i];
        out[n] = 0;
        return n;
    }
};

// Text pasted into a command line: line breaks and tabs become spaces and
// other control or non-ASCII bytes are dropped, so a paste can never press
// Enter or send a control key. Returns the bytes written to `out`.
inline uint32_t ForLine(const char* in, uint32_t n, char* out, uint32_t cap) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < n && in[i] && k + 1 < cap; ++i) {
        const char c = in[i];
        if (c == '\n' || c == '\r' || c == '\t') {
            if (k && out[k - 1] != ' ') out[k++] = ' ';
        } else if (c >= 32 && c <= 126) out[k++] = c;
    }
    if (cap) out[k] = 0;
    return k;
}

}  // namespace kos::ui::clipboard
