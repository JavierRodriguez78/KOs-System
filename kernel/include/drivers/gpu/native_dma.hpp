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
    // Nonzero identity of this translation context for this owner lifetime.
    // Never reuse it, including after reset or rebinding the same requester.
    uint64_t incarnation;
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
// returns fresh, exclusively leased, zeroed RAM with a globally unique
// nonzero token among outstanding pins; a false return acquires nothing.
// A physical-pin contract violation may have already corrupted ownership;
// the current adapter has no reconciliation or duplicate-pin recovery API. Map is atomic on false and returns a separate bus address on
// success. Map and Synchronize must check the supplied incarnation against
// the current domain atomically with the operation; a retired or replaced
// context cannot authorize a new operation. Operations and context changes
// are serialized by the GPU manager, including the use of returned bus spans.
// Remove targets the ORIGINAL incarnation (not the currently bound one).
// It must prove no in-flight access, remove that translation, and complete
// invalidation before reporting success; a vanished context is only removable
// if its retirement/invalidation can be proven. On false, do NOT release backing RAM.
// RetireDomain fails closed (blocks new submissions/mappings even on failure),
// quiesces all device access to this owner across ALL its incarnations and
// cannot reactivate that lifetime.
// Never enable PCI bus mastering through this interface.
class Adapter {
public:
    virtual Domain CheckDomain(Owner) = 0;
    virtual bool PinZeroed(Owner, uint32_t rounded, PinnedRam&) = 0;
    virtual bool Map(Owner, uint64_t incarnation, const PinnedRam&, Access, BusSpan&) = 0;
    virtual bool Synchronize(Owner, uint64_t incarnation, const PinnedRam&, Access, Sync,
                             uint32_t offset, uint32_t bytes) = 0;
    virtual bool Remove(Owner, uint64_t incarnation, const PinnedRam&, const BusSpan&) = 0;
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
        uint64_t incarnation;
        PinnedRam ram;
        BusSpan bus;
        Access access;
        uint32_t rounded, requested;
        bool mapped;
        bool retirement_required;
    };
    Adapter& adapter_;
    Lease leases_[MaxLeases]{};
    uint64_t generation_ = 0;
    bool pin_ownership_lost_ = false;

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
               d.incarnation && d.bus_limit >= PageSize * 2 - 1;
    }
    void QuarantineOwner(Owner owner) {
        for (auto& l : leases_)
            if (l.state != State::Free && Same(l.owner, owner))
                l.state = State::Quarantine;
    }
    // Physical RAM, unlike IOVA, must be exclusive across ALL owners and
    // incarnations, including quarantined pins. A token must also identify a
    // single outstanding backing lease. Check before any Map or disposal.
    static bool PhysicalKnown(const Lease& l) {
        return l.ram.token && l.ram.physical.bytes == l.rounded &&
               ValidSpan(l.ram.physical.base, l.rounded, ~uint64_t(0));
    }
    bool ConflictingPin(const Lease& slot) const {
        if (!slot.ram.token) return true;
        for (const auto& l : leases_) {
            if (&l == &slot || l.state == State::Free) continue;
            if (slot.ram.token == l.ram.token ||
                !PhysicalKnown(slot) || !PhysicalKnown(l)) return true;
            const auto a=slot.ram.physical.base, b=l.ram.physical.base;
            if (a<=b ? b-a<slot.rounded : a-b<l.rounded) return true;
        }
        return false;
    }
    void LosePinOwnership() {
        // The adapter may already have zeroed another owner's RAM. Even
        // positive domain retirement cannot disambiguate duplicate tokens
        // or pins. Fail closed permanently for this broker, retain charges
        // and backing leases, and let the manager retire all domains.
        // No recovery/scrub is safe under the current adapter contract.
        pin_ownership_lost_ = true;
        for (auto& l : leases_)
            if (l.state != State::Free) l.state = State::Quarantine;
    }
    // Distinct owners may legitimately reuse a numerical IOVA in isolated
    // domains; compare only translations of the same owner/incarnation.
    // Use full rounded bus spans, not user-visible logical lengths.
    bool ConflictingBus(const Lease& slot, bool span_valid) const {
        for (const auto& l : leases_) {
            if (&l == &slot || l.state == State::Free || !l.mapped ||
                !Same(l.owner, slot.owner) || l.incarnation != slot.incarnation) continue;
            // A successful Map with malformed extent cannot rule out aliasing.
            if (!span_valid || l.bus.bytes != l.rounded ||
                !ValidSpan(l.bus.base, l.rounded, ~uint64_t(0))) return true;
            const auto a=slot.bus.base, b=l.bus.base;
            if (a<=b ? b-a<slot.rounded : a-b<l.rounded) return true;
        }
        return false;
    }
    void RequireOwnerRetirement(Owner owner) {
        QuarantineOwner(owner);
        for (auto& l : leases_)
            if (l.state != State::Free && Same(l.owner, owner))
                l.retirement_required = true;
    }
    bool ValidateOwner(Owner owner, const Domain& d) {
        bool valid = DomainReady(d);
        for (const auto& l : leases_) {
            if (l.state == State::Free || !Same(l.owner, owner)) continue;
            if (l.incarnation != d.incarnation ||
                (l.mapped && !ValidSpan(l.bus.base, l.rounded, d.bus_limit)))
                valid = false;
        }
        // A replaced or no longer admissible domain invalidates every lease
        // belonging to that owner, not merely the handle used to notice it.
        if (!valid) QuarantineOwner(owner);
        return valid;
    }
    bool StillAuthorized(const Lease& l) {
        return ValidateOwner(l.owner, adapter_.CheckDomain(l.owner));
    }
    Result Dispose(Lease& l) {
        // Revoke public/internal usability before any potentially failing operation.
        l.state = State::Quarantine;
        // Once the adapter has reported conflicting translations, removing
        // either mapping individually cannot prove the other is unaffected.
        // Wait for explicit retirement of the owner's entire domain.
        if (pin_ownership_lost_ || l.retirement_required || !l.ram.token)
            return Result::Quarantined;
        if (l.mapped && !adapter_.Remove(l.owner, l.incarnation, l.ram, l.bus))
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
        if (pin_ownership_lost_) return Result::Quarantined;
        const uint32_t rounded = (bytes + PageSize - 1) & ~(PageSize - 1);
        Lease* slot = nullptr;
        for (auto& l : leases_) {
            if (l.state == State::Quarantine && Same(l.owner, owner))
                return Result::Quarantined;
            if (l.state == State::Free && !slot) slot = &l;
        }
        const Domain d = adapter_.CheckDomain(owner);
        if (!ValidateOwner(owner, d))
            return Charged(owner) ? Result::Quarantined : Result::NoIsolation;
        if (rounded > OwnerQuota - Charged(owner) ||
            rounded > GlobalQuota - TotalCharged()) return Result::Quota;
        if (!slot || generation_ == ~uint64_t(0)) return Result::Busy;

        PinnedRam ram{};
        if (!adapter_.PinZeroed(owner, rounded, ram)) {
            return ValidateOwner(owner, adapter_.CheckDomain(owner))
                ? Result::PinFailed : Result::Quarantined;
        }
        // A successful pin owns a backing lease even if the adapter reports
        // an invalid range. Only the adapter may release its own pin.
        *slot = {State::Pinned, owner, {++generation_}, d.incarnation, ram, {}, access,
                 rounded, bytes, false, false};
        if (ConflictingPin(*slot)) {
            LosePinOwnership();
            return Result::Quarantined;
        }
        // The pin operation may fail to preserve the admitted context.
        // No translation is attempted unless it remains the same incarnation.
        if (!StillAuthorized(*slot)) {
            Dispose(*slot);
            return Result::Quarantined;
        }
        // Non-PAE i386 cannot safely represent high physical RAM. Bus addresses
        // have their own independently verified width and may differ from RAM.
        if (!ram.token || ram.physical.bytes != rounded ||
            !ValidSpan(ram.physical.base, rounded, 0xffffffffull)) {
            return Dispose(*slot) == Result::Ok ? Result::Address : Result::Quarantined;
        }
        BusSpan bus{};
        if (!adapter_.Map(owner, d.incarnation, ram, access, bus)) {
            const bool valid = StillAuthorized(*slot);
            const auto disposed = Dispose(*slot);
            return valid && disposed == Result::Ok ? Result::MapFailed : Result::Quarantined;
        }
        slot->bus = bus;
        slot->mapped = true;
        const bool span_valid = bus.bytes == rounded && ValidSpan(bus.base, rounded, d.bus_limit);
        if (ConflictingBus(*slot, span_valid)) {
            RequireOwnerRetirement(owner);
            return Result::Quarantined;
        }
        if (!span_valid) {
            const auto disposed = Dispose(*slot);
            // Revalidate the other leases even when this returned range is bad.
            const bool valid = ValidateOwner(owner, adapter_.CheckDomain(owner));
            return valid && disposed == Result::Ok ? Result::Address : Result::Quarantined;
        }
        // A replaced domain after a successful Map must not publish a handle.
        // Retain the old incarnation and pin until proven removal.
        if (!StillAuthorized(*slot)) return Result::Quarantined;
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
        const bool synced = adapter_.Synchronize(owner, l->incarnation, l->ram,
                                                  l->access, target, offset, bytes);
        if (!StillAuthorized(*l)) return Result::Quarantined;
        if (!synced) {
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
        for (auto& l : leases_) {
            if (l.state == State::Free || !Same(l.owner, owner)) continue;
            // Retirement has proven quiescence across every incarnation.
            // Remove still has to confirm invalidation of the original map.
            l.retirement_required = false;
            if (Dispose(l) != Result::Ok) result = Result::Quarantined;
        }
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
