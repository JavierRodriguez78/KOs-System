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

// Application profile: bounded slots and delayed reuse, instead of consuming
// a port forever. Serialized by the DNS broker. Every allocation still
// obtains an independent ID and unbiased port from trusted hardware.
class TimedPool {
    struct Slot {
        uint64_t until{};
        uint16_t port{};
        bool live{};
    };
    Slot slots_[128]{};
public:
    static constexpr uint64_t QuarantineUs = 30000000u;
    int32_t Allocate(SeedSource read, uint64_t now, Identity& out) {
        if (!read) return KOS_SC_E_UNAVAILABLE;
        Slot* free = nullptr;
        for (auto& s : slots_) {
            if (!s.live && (!s.port || now >= s.until)) {
                if (!free) free = &s;
            }
        }
        if (!free) return KOS_SC_E_CAPACITY;
        for (unsigned attempt = 0; attempt < MaxDraws; ++attempt) {
            uint8_t bytes[4]{};
            if (read(bytes, sizeof(bytes)) != KOS_SC_OK) return KOS_SC_E_UNAVAILABLE;
            const auto id = uint16_t(uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8));
            const auto sample = unsigned(bytes[2]) | (unsigned(bytes[3]) << 8);
            if (sample >= (65536u / PortCount) * PortCount) continue;
            const auto port = uint16_t(FirstPort + sample % PortCount);
            bool busy = false;
            for (const auto& s : slots_) {
                if (s.port == port && (s.live || now < s.until)) { busy = true; break; }
            }
            if (busy) continue;
            *free = {0, port, true};
            out = {id, port};
            return KOS_SC_OK;
        }
        return KOS_SC_E_CAPACITY;
    }

    void Retire(uint16_t port, uint64_t now) {
        for (auto& s : slots_) {
            if (s.port == port && s.live) {
                s.live = false;
                // Fail safe if the time counter reaches its representable end.
                s.until = now > ~uint64_t(0) - QuarantineUs ? ~uint64_t(0) : now + QuarantineUs;
                return;
            }
        }
    }
};
}
