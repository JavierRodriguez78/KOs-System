#pragma once
#include <common/types.hpp>

namespace kos::drivers::gpu::native_dma {
using namespace kos::common;

// Preparatory common contract for native GPUs. No physical adapter is
// instantiated yet. Only trusted kernel callers may construct these types.
constexpr uint32_t PageSize = 4096;
constexpr uint32_t MaxBuffer = 1024 * 1024;
constexpr uint32_t OwnerQuota = 4 * MaxBuffer;
constexpr uint32_t GlobalQuota = 16 * MaxBuffer;
constexpr unsigned MaxLeases = 16;
struct Owner { uint64_t lifetime; }; // unique process/domain lifetime, not a recycled PID
struct Handle { uint64_t value; };
struct PhysicalSpan { uint64_t base; uint32_t bytes; };
struct BusSpan { uint64_t base; uint32_t bytes; };
struct PinnedRam { uint64_t token; PhysicalSpan physical; };
struct DeviceMemory { uint64_t token, offset, bytes; }; // VRAM is not pinned host RAM
struct Domain {
    bool verified, isolated, bus_master_disabled;
    uint64_t bus_limit; // inclusive, trusted platform/device address limit
};
enum class Access : uint8_t { DeviceRead, DeviceWrite, Bidirectional };
enum class Sync : uint8_t { ForDevice, ForCpu };
enum class Result : uint8_t {
    Ok, Invalid, NoIsolation, Busy, Quota, StaleOrForeign, PinFailed,
    Address, MapFailed, SyncFailed, Quarantined
};

inline bool ValidSpan(uint64_t base, uint32_t bytes, uint64_t limit) {
    return base != 0 && !(base & (PageSize - 1)) && bytes != 0 &&
           !(bytes & (PageSize - 1)) && base <= limit &&
           uint64_t(bytes - 1) <= limit - base;
}
inline bool ValidAccess(Access a) {
    return a == Access::DeviceRead || a == Access::DeviceWrite || a == Access::Bidirectional;
}

// Adapter obligations: enforce exclusive ownership, translated requester
// isolation (IOMMU or independently validated equivalent), no identity
// fallback, no aliases to kernel/device/framebuffer/other owners. PinZeroed
// returns fresh, exclusively leased, zeroed RAM; a false return acquires
// nothing. Map is atomic on false and returns a separate bus address on
// success. The platform must enforce access rights and synchronization.
// Remove must prove no in-flight access, remove the translation, and complete
// invalidation before reporting success. On false, do NOT release backing RAM.
// RetireDomain fails closed (blocks new submissions/mappings even on failure),
// quiesces all device access to this owner and cannot reactivate that lifetime.
// Never enable PCI bus mastering through this interface.
class Adapter {
public:
    virtual Domain CheckDomain(Owner) = 0;
    virtual bool PinZeroed(Owner, uint32_t rounded, PinnedRam&) = 0;
    virtual bool Map(Owner, const PinnedRam&, Access, BusSpan&) = 0;
    virtual bool Synchronize(Owner, const PinnedRam&, Access, Sync, uint32_t offset,
                             uint32_t bytes) = 0;
    virtual bool Remove(Owner, const PinnedRam&, const BusSpan&) = 0;
    virtual void ScrubAndUnpin(Owner, const PinnedRam&) = 0;
    virtual bool RetireDomain(Owner) = 0;
protected:
    ~Adapter() = default;
};

// Broker lifetime must extend beyond every outstanding or quarantined lease.
// Serialize all operations using the future kernel GPU manager's lock; never
// call from IRQ context or while interrupts are disabled. The host simulator
// is the only caller. Neither handles nor physical/bus spans are a user ABI.
class Broker {
    enum class State : uint8_t { Free, Pinned, Mapped, Quarantine };
    struct Lease {
        State state;
        Owner owner;
        Handle handle;
        PinnedRam ram;
        BusSpan bus;
        Access access;
        uint32_t rounded, requested;
        bool mapped;
    };
    Adapter& adapter_;
    Lease leases_[MaxLeases]{};
    uint64_t generation_ = 0;

    static bool Same(Owner a, Owner b) { return a.lifetime == b.lifetime; }
    Lease* Find(Owner owner, Handle h) {
        if (!owner.lifetime || !h.value) return nullptr;
        for (auto& l : leases_)
            if (l.state != State::Free && Same(l.owner, owner) && l.handle.value == h.value)
                return &l;
        return nullptr;
    }
    static bool DomainReady(const Domain& d) {
        return d.verified && d.isolated && d.bus_master_disabled &&
               d.bus_limit >= PageSize * 2 - 1;
    }
    bool StillAuthorized(Lease& l) {
        const Domain d = adapter_.CheckDomain(l.owner);
        if (!DomainReady(d) || !ValidSpan(l.bus.base, l.rounded, d.bus_limit)) {
            l.state = State::Quarantine;
            return false;
        }
        return true;
    }
    Result Dispose(Lease& l) {
        // Revoke public/internal usability before any potentially failing operation.
        l.state = State::Quarantine;
        // A broken adapter without a release token cannot safely free RAM.
        if (!l.ram.token) return Result::Quarantined;
        if (l.mapped && !adapter_.Remove(l.owner, l.ram, l.bus))
            return Result::Quarantined;
        adapter_.ScrubAndUnpin(l.owner, l.ram);
        l = {};
        return Result::Ok;
    }
public:
    explicit Broker(Adapter& a) : adapter_(a) {}
    Broker(const Broker&) = delete;
    Broker& operator=(const Broker&) = delete;
    uint32_t Charged(Owner owner) const {
        uint32_t bytes = 0;
        for (const auto& l : leases_)
            if (l.state != State::Free && Same(l.owner, owner)) bytes += l.rounded;
        return bytes;
    }
    uint32_t TotalCharged() const {
        uint32_t bytes = 0;
        for (const auto& l : leases_) if (l.state != State::Free) bytes += l.rounded;
        return bytes;
    }
    Result Allocate(Owner owner, uint32_t bytes, Access access, Handle& out) {
        out = {};
        if (!owner.lifetime || !bytes || bytes > MaxBuffer || !ValidAccess(access))
            return Result::Invalid;
        const uint32_t rounded = (bytes + PageSize - 1) & ~(PageSize - 1);
        Lease* slot = nullptr;
        for (auto& l : leases_) {
            if (l.state == State::Quarantine && Same(l.owner, owner))
                return Result::Quarantined;
            if (l.state == State::Free && !slot) slot = &l;
        }
        const Domain d = adapter_.CheckDomain(owner);
        if (!DomainReady(d)) return Result::NoIsolation;
        if (rounded > OwnerQuota - Charged(owner) ||
            rounded > GlobalQuota - TotalCharged()) return Result::Quota;
        if (!slot || generation_ == ~uint64_t(0)) return Result::Busy;

        PinnedRam ram{};
        if (!adapter_.PinZeroed(owner, rounded, ram)) return Result::PinFailed;
        // A successful pin owns a backing lease even if the adapter reports
        // an invalid range. Only the adapter may release its own pin.
        *slot = {State::Pinned, owner, {++generation_}, ram, {}, access,
                 rounded, bytes, false};
        // Non-PAE i386 cannot safely represent high physical RAM. Bus addresses
        // have their own independently verified width and may differ from RAM.
        if (!ram.token || ram.physical.bytes != rounded ||
            !ValidSpan(ram.physical.base, rounded, 0xffffffffull)) {
            return Dispose(*slot) == Result::Ok ? Result::Address : Result::Quarantined;
        }
        BusSpan bus{};
        if (!adapter_.Map(owner, ram, access, bus)) {
            Dispose(*slot);
            return Result::MapFailed;
        }
        slot->bus = bus;
        slot->mapped = true;
        if (bus.bytes != rounded || !ValidSpan(bus.base, rounded, d.bus_limit)) {
            return Dispose(*slot) == Result::Ok ? Result::Address : Result::Quarantined;
        }
        slot->state = State::Mapped;
        out = slot->handle;
        return Result::Ok;
    }
    Result BusForKernel(Owner owner, Handle h, BusSpan& out) {
        out = {};
        Lease* l = Find(owner, h);
        if (!l) return Result::StaleOrForeign;
        if (l->state != State::Mapped || !StillAuthorized(*l)) return Result::Quarantined;
        // Return the logical size, not padding available for the mapping.
        out = {l->bus.base, l->requested};
        return Result::Ok;
    }
    Result Synchronize(Owner owner, Handle h, Sync target, uint32_t offset, uint32_t bytes) {
        Lease* l = Find(owner, h);
        if (!l) return Result::StaleOrForeign;
        if (l->state != State::Mapped || !StillAuthorized(*l)) return Result::Quarantined;
        if ((target != Sync::ForDevice && target != Sync::ForCpu) || !bytes ||
            offset >= l->requested || bytes > l->requested - offset)
            return Result::Invalid;
        if (!adapter_.Synchronize(owner, l->ram, l->access, target, offset, bytes)) {
            l->state = State::Quarantine;
            return Result::SyncFailed;
        }
        return Result::Ok;
    }
    Result Release(Owner owner, Handle h) {
        Lease* l = Find(owner, h);
        return l ? Dispose(*l) : Result::StaleOrForeign;
    }
    Result RevokeOwner(Owner owner) {
        if (!owner.lifetime) return Result::Invalid;
        for (auto& l : leases_)
            if (l.state != State::Free && Same(l.owner, owner)) l.state = State::Quarantine;
        if (!adapter_.RetireDomain(owner)) return Result::Quarantined;
        Result result = Result::Ok;
        for (auto& l : leases_)
            if (l.state != State::Free && Same(l.owner, owner) && Dispose(l) != Result::Ok)
                result = Result::Quarantined;
        return result;
    }
    // Revoke leases, not unused platform domains; the platform reset must
    // additionally retire all requester/domains and prevent new admission.
    Result RevokeAll() {
        // Snapshot unique owner lifetimes, so failure for one cannot stop
        // revocation of others and no lease is retried during the same reset.
        Owner owners[MaxLeases]{};
        unsigned n = 0;
        for (const auto& l : leases_) {
            if (l.state == State::Free) continue;
            bool seen = false;
            for (unsigned i = 0; i < n; ++i) if (Same(owners[i], l.owner)) seen = true;
            if (!seen) owners[n++] = l.owner;
        }
        Result result = Result::Ok;
        for (unsigned i = 0; i < n; ++i)
            if (RevokeOwner(owners[i]) != Result::Ok) result = Result::Quarantined;
        return result;
    }
};
}
