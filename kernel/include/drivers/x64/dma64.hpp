#pragma once
// x86-64 DMA memory with each device's real address limit (#388).
//
// A device reaches only what its bus addresses can name: a 32-bit device
// below 4 GiB, a virtio 1.0 device anywhere (64-bit descriptors). The mask
// is the device's own (from its standard or what it reports), never "the
// CPU's": every page handed to a device is checked against it, a frame
// beyond it is given back and another one taken, and when none fits the
// allocation fails (it is never truncated, never silently above the mask).
//
// No IOMMU is used: bus addresses are physical addresses. The kernel side
// keeps every DMA page out of any process's reach (they are kernel frames).
//
// Pure: kernel/arch/x86_64/drivers64.cpp and the host tests run the same code.
#include <common/types.hpp>

namespace kos::x64drv::dma {
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint64_t kPage = 4096;

inline uint64_t Mask(uint32_t bits) { return bits >= 64 ? ~uint64_t(0) : (uint64_t(1) << bits) - 1; }
inline uint32_t Bits(uint64_t mask) {
    uint32_t n = 0;
    while (n < 64 && (mask >> n) & 1) ++n;
    return n;
}
// [pa, pa + bytes) addressable by a device with this mask
inline bool Fits(uint64_t pa, uint64_t bytes, uint64_t mask) {
    if (!bytes || pa > ~uint64_t(0) - (bytes - 1)) return false;
    return pa + (bytes - 1) <= mask;
}

// What a device can address, by its kind (kernel/docs/x86_64-drivers.md)
enum class Kind : uint32_t {
    VirtioModern,   // VIRTIO_F_VERSION_1: 64-bit descriptor and ring addresses
    VirtioLegacy,   // a 32-bit queue page number: 44 bits
    Isa,            // the 8237: 24 bits (none driven)
    Pci32,          // a 32-bit bus master (no 64-bit addressing)
};
inline uint64_t MaskOf(Kind k) {
    switch (k) {
    case Kind::VirtioModern: return Mask(64);
    case Kind::VirtioLegacy: return Mask(44);
    case Kind::Isa: return Mask(24);
    case Kind::Pci32: return Mask(32);
    }
    return Mask(32);
}

// Frames from the kernel's pool
struct Source {
    virtual uint64_t Alloc() = 0;          // a 4 KiB frame, 0 when none is left
    virtual void Free(uint64_t pa) = 0;
    virtual ~Source() = default;
};

// Pages for one device: each within its mask, zeroed by the caller's view
class Pool {
public:
    Pool(Source& s, uint64_t mask) : s_(s), mask_(mask) {}
    // A page the device can reach, 0 when there is none. Frames beyond the
    // mask met on the way go back to the source.
    uint64_t Page() {
        uint64_t aside[kTries];
        uint32_t n = 0;
        uint64_t got = 0;
        while (n < kTries) {
            const uint64_t pa = s_.Alloc();
            if (!pa) break;
            if (Fits(pa, kPage, mask_)) { got = pa; break; }
            aside[n++] = pa;
            ++refused_;
        }
        while (n) s_.Free(aside[--n]);
        if (got) ++pages_;
        return got;
    }
    void Free(uint64_t pa) {
        s_.Free(pa);
        --pages_;
    }
    uint64_t MaskValue() const { return mask_; }
    uint32_t Pages() const { return pages_; }
    uint32_t Refused() const { return refused_; }   // frames seen beyond the mask
    static constexpr uint32_t kTries = 64;
private:
    Source& s_;
    uint64_t mask_;
    uint32_t pages_ = 0, refused_ = 0;
};

}  // namespace kos::x64drv::dma
