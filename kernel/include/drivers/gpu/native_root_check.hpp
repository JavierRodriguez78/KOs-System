#pragma once
#include <drivers/gpu/native_static_root.hpp>
#include <drivers/gpu/native_pci_conflicts.hpp>
#include <drivers/gpu/native_pci_mcfg.hpp>
#include <boot/boot_exclusions.hpp>

namespace kos::drivers::gpu::native_root_check {
namespace sr=kos::drivers::gpu::native_static_root;
namespace root=kos::drivers::gpu::native_root;
namespace pci=kos::drivers::gpu::native_pci;
namespace mcfg=kos::drivers::gpu::native_mcfg;
using namespace kos::common;

enum class State:uint8_t {
    NotMemory, RootUnknown, ExtentUnknown, Disabled, RouteDenied,
    TranslationDenied, EcamUnknown, EcamOverlap, RamUnknown, RamOverlap,
    BootUnknown, BootOverlap, PeerUnknown, PeerConflict, Consistent
};
struct Summary { unsigned memory=0, root_unknown=0, extent_unknown=0, denied=0, consistent=0;
    unsigned boot_unknown=0, boot_overlap=0; };

// Compare independent, read-only declarations. Even Consistent is not
// allocation authority: there is no Resource conversion, lease or address
// returned; ROM/bridge BAR extents, VF resources, host assignments and firmware ownership remain unknown.
template<class RamOverlap,class BootOverlap>
State Check(const sr::Evidence& roots,const pci::BridgeTable& bridges,
            const pci::Device& d,const pci::EaEvidence& ea,
            const pci::ConflictEvidence& peers,const mcfg::Evidence& ecam,
            bool ram_known,RamOverlap ram_overlap,BootOverlap boot_overlap,unsigned index) {
    if(index>=6)return State::NotMemory;
    const auto& bar=d.bars[index];
    if(!pci::MemoryBase(bar))return State::NotMemory;
    if(roots.state!=sr::State::Declared||!roots.count||roots.count>sr::MaxRoots)
        return State::RootUnknown;
    const root::Evidence* selected=nullptr;
    for(unsigned i=0;i<roots.count;++i) {
        const auto& r=roots.entries[i].resource;
        if(r.state!=root::State::Declared||r.count>root::MaxWindows||!r.has_buses)
            return State::RootUnknown;
        if(r.root.segment==0&&d.bus>=r.first_bus&&d.bus<=r.last_bus) {
            if(selected)return State::RootUnknown;
            selected=&r;
        }
    }
    // Conventional segment-zero inventory and bridge graph rooted at bus 0.
    if(!selected||selected->root.root_bus||selected->first_bus)return State::RootUnknown;
    const auto size=pci::DeclaredSize(bar,ea.bars[index]);
    if(!size||ea.state!=pci::EaState::Declared)return State::ExtentUnknown;
    if(!d.memory_enabled)return State::Disabled;
    const auto route=bridges.Route(d.bus);
    if(!(route.state==pci::RouteState::Routed||
         (d.bus==0&&route.state==pci::RouteState::RootUnverified)))return State::RouteDenied;
    for(unsigned i=0;i<route.depth;++i)
        if(bridges.entries[route.indices[i]].subordinate>selected->last_bus)
            return State::RouteDenied;
    // On bus 0, Forward reports RootUnverified before checking branch
    // windows; an active downstream window overlapping a root BAR is still
    // a contradiction. Never ignore that window solely for root devices.
    if(d.bus==0)for(unsigned i=0;i<bridges.count;++i) {
        const auto& bridge=bridges.entries[i];
        if(!bridge.memory_enabled)continue;
        const pci::BridgeWindow windows[]={bridge.memory,bridge.prefetch};
        for(const auto& w:windows)
            if(w.state==pci::WindowState::Declared&&root::Overlaps({bar.base,bar.base+size-1},{w.first,w.last}))
                return State::RouteDenied;
    }
    root::Span translated{};
    const auto match=root::TranslateRouted(*selected,bridges,{0,0},d.bus,bar.base,size,
                                            bar.prefetchable,false,0xffffffffull,translated);
    if(match!=root::Match::Candidate)
        return match==root::Match::RouteDenied?State::RouteDenied:State::TranslationDenied;
    // Compare host-physical range, never the bus address, against ECAM/RAM.
    if(ecam.count>mcfg::MaxAllocations)return State::EcamUnknown;
    if(ecam.Overlap(translated.first,size)==mcfg::OverlapState::Overlap)return State::EcamOverlap;
    if(ecam.Bus(0,d.bus)!=mcfg::BusState::Listed||
       ecam.Overlap(translated.first,size)!=mcfg::OverlapState::NoDeclaredOverlap)
        return State::EcamUnknown;
    if(!ram_known)return State::RamUnknown;
    if(ram_overlap(translated.first,size))return State::RamOverlap;
    const auto boot=boot_overlap(translated.first,size);
    if(boot==kos::boot::Exclusion::Overlap)return State::BootOverlap;
    if(boot!=kos::boot::Exclusion::Clear)return State::BootUnknown;
    const auto bridge_resources=pci::InspectBridgeResources(bridges,peers.other_headers,d,ea);
    if(peers.same_page||peers.ea_hit||peers.rom_hits||bridge_resources.hits)return State::PeerConflict;
    // Cross-function inspection does not compare the device's own BARs.
    bool own_unknown=false;
    for(unsigned i=0;i<6;++i)if(i!=index&&pci::MemoryBase(d.bars[i])) {
        const auto& b=d.bars[i];const auto n=pci::DeclaredSize(b,ea.bars[i]);
        if(pci::Contains(bar.base,size,b.base)||pci::Contains(b.base,n,bar.base))
            return State::PeerConflict;
        if(!n)own_unknown=true;
    }
    if(peers.incomplete||peers.unknown||peers.rom_unknown||own_unknown||
       bridge_resources.incomplete||bridge_resources.unresolved)return State::PeerUnknown;
    return State::Consistent;
}
template<class RamOverlap,class BootOverlap>
Summary Inspect(const sr::Evidence& roots,const pci::BridgeTable& bridges,
                const pci::Device& d,const pci::EaEvidence& ea,
                const pci::ConflictEvidence& peers,const mcfg::Evidence& ecam,
                bool ram_known,RamOverlap overlap,BootOverlap boot_overlap) {
    Summary s{};
    for(unsigned i=0;i<6;++i) {
        auto state=Check(roots,bridges,d,ea,peers,ecam,ram_known,overlap,boot_overlap,i);
        if(state==State::NotMemory)continue;
        ++s.memory;
        if(state==State::RootUnknown)++s.root_unknown;
        else if(state==State::ExtentUnknown)++s.extent_unknown;
        else if(state==State::Consistent)++s.consistent;
        else {
            ++s.denied;
            if(state==State::BootUnknown)++s.boot_unknown;
            if(state==State::BootOverlap)++s.boot_overlap;
        }
    }
    return s;
}
}
