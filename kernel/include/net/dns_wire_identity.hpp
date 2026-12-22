#pragma once
#include <kos/user_syscall.h>

namespace kos::net::dns_wire {
constexpr uint16_t FirstPort = 40000u;
constexpr unsigned PortCount = 8000u;
constexpr unsigned MaxDraws = 8u;
struct Identity { uint16_t id, port; };
using SeedSource = int32_t (*)(uint8_t*, uint32_t);

// Serialized by the caller. Never reuse a port within this pilot boot,
// including after cancel, timeout or CNAME. Reserve only after a full seed.
// The finite range is deliberately isolated from the legacy resolver.
class Pool {
    uint8_t used_[PortCount / 8]{};
    unsigned allocated_ = 0;
public:
    int32_t Allocate(SeedSource read, Identity& out) {
        if (!read) return KOS_SC_E_UNAVAILABLE;
        if (allocated_ == PortCount) return KOS_SC_E_CAPACITY;
        for (unsigned attempt = 0; attempt < MaxDraws; ++attempt) {
            uint8_t bytes[4]{};
            if (read(bytes, sizeof(bytes)) != KOS_SC_OK)
                return KOS_SC_E_UNAVAILABLE;
            const auto id = uint16_t(uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8));
            const auto sample = unsigned(bytes[2]) | (unsigned(bytes[3]) << 8);
            // Reject the tail rather than bias the selected port.
            if (sample >= (65536u / PortCount) * PortCount) continue;
            const auto index = sample % PortCount;
            const uint8_t bit = uint8_t(1u << (index & 7u));
            if (used_[index / 8] & bit) continue;
            used_[index / 8] |= bit;
            ++allocated_;
            out = {id, uint16_t(FirstPort + index)};
            return KOS_SC_OK;
        }
        // No guessed or deterministic fallback on collisions or exhaustion.
        return KOS_SC_E_CAPACITY;
    }
};
}
