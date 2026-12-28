#pragma once
#include <drivers/gpu/native_pci.hpp>

namespace kos::drivers::gpu::nvidia_tu116 {
using namespace kos::common;

// NVIDIA nv_ref.h (NV_PMC_BOOT_0 at BAR0+0); nova-core/gpu.rs (TU116=0x168).
// Offline plan and decoder only: no hardware accessor or mapper here.
constexpr uint32_t Boot0Offset=0;
constexpr uint16_t ChipId=0x168;
enum class Gate : uint8_t {
    Planned, OtherBoard, UnsafeBench, InactiveMemory, ActiveBusMaster,
    InvalidAperture
};
struct ProbePlan {
    native_pci::PagePlan page{};
    native_pci::Result aperture=native_pci::Result::NoExtent;
};
inline bool Candidate(const native_pci::Device& d) {
    return d.vendor==0x10de && d.device==0x2182 &&
           d.subsystem_vendor==0x103c && d.subsystem_device==0x8556 &&
           d.revision==0xa1 && d.slot<32 && d.function<8 &&
           d.subclass==0 && d.interface_id==0;
}
// A future platform must supply a fresh PCI snapshot, independently verified
// BAR0 extent and recovery bench under an exclusive lease. The boolean
// is a planning input, not a credential or physical access permission.
inline Gate PlanBoot0(const native_pci::Device& d,
                      const native_pci::Resource& assigned_bar0,
                      bool verified_recovery_bench, uint32_t virtual_base,
                      ProbePlan& out) {
    out={};
    if (!Candidate(d)) return Gate::OtherBoard;
    if (!verified_recovery_bench) return Gate::UnsafeBench;
    if (!d.memory_enabled) return Gate::InactiveMemory;
    if (d.bus_master) return Gate::ActiveBusMaster;
    if (d.bars[0].prefetchable) {
        out.aperture=native_pci::Result::BadBar;
        return Gate::InvalidAperture;
    }
    out.aperture=native_pci::PlanWindow(d.bars[0],assigned_bar0,Boot0Offset,4,
                                       virtual_base,native_pci::PageSize,out.page);
    return out.aperture==native_pci::Result::Ok ? Gate::Planned : Gate::InvalidAperture;
}
enum class Identity : uint8_t { InvalidRead, Unstable, OtherChip, Tu116 };
struct Silicon { uint16_t chip; uint8_t major, minor; };
// Decode two independent little-endian samples. PCI and silicon revisions
// are separate evidence. Deny newer extended architecture encodings.
inline Identity DecodeBoot0(uint32_t first, uint32_t second, Silicon& out) {
    out={};
    if (!first || first==0xffffffffu || !second || second==0xffffffffu)
        return Identity::InvalidRead;
    if (first!=second) return Identity::Unstable;
    const uint16_t chip=uint16_t((first>>20)&0x1ffu);
    if ((first&0x100u) || chip!=ChipId) return Identity::OtherChip;
    out={chip,uint8_t((first>>4)&15u),uint8_t(first&15u)};
    return Identity::Tu116;
}
}
