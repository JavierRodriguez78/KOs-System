#pragma once
#include <drivers/gpu/native_dma_reservations.hpp>
#include <drivers/gpu/native_pci_peers.hpp>

namespace kos::drivers::gpu::native_dma_peer_units {
namespace res=native_dma_reservations;
namespace pci=native_pci;
namespace fw=iommu_firmware;

// Compare declarations only for conventional peers sharing a slot,
// bus, or downstream bridge. Bound the number of firmware lookups;
// a partial inventory or exceeded budget cannot imply consistency.
constexpr unsigned MaxPeers=16;
enum class State:common::uint8_t { Unavailable, Incomplete, BudgetExceeded, Compared };
struct Evidence {
    State state=State::Incomplete;
    res::State target=res::State::Unavailable;
    unsigned peers=0,same=0,different=0,alias_affected=0,unknown=0;
};
inline const char* Name(State state) {
    switch(state) {
        case State::Unavailable:return "unavailable";
        case State::Incomplete:return "incomplete";
        case State::BudgetExceeded:return "budget-exceeded";
        case State::Compared:return "compared";
    }
    return "incomplete";
}
inline Evidence Inspect(const fw::Result& result,const fw::DmarSnapshot& dmar,
                        const fw::IvrsSnapshot& ivrs,const pci::EndpointTable& endpoints,
                        const pci::BridgeTable& bridges,const pci::Device& target) {
    const auto topology=pci::InspectPeers(endpoints,bridges,target);
    if(topology.state==pci::PeerState::Incomplete)return {};
    Evidence out{};
    out.peers=topology.same_slot+topology.same_bus+topology.common_bridge;
    out.unknown=out.peers;
    if(result.state!=fw::State::Advertised) {
        out.state=State::Unavailable;return out;
    }
    if(out.peers>MaxPeers) {out.state=State::BudgetExceeded;return out;}
    const auto selected=res::Inspect(result,dmar,ivrs,bridges,target);
    out.target=selected.state;
    if(selected.state!=res::State::Declared || !selected.unit_offset)return out;
    const auto route=bridges.Trace(target.bus);
    unsigned seen=0;
    for(unsigned i=0;i<endpoints.count;++i) {
        const auto& d=endpoints.entries[i].device;
        if(pci::SameFunction(d,target))continue;
        if(d.bus!=target.bus && !pci::CommonBridge(route,bridges.Trace(d.bus)))continue;
        ++seen;
        const auto peer=res::Inspect(result,dmar,ivrs,bridges,d);
        // Alias-affected includes incoming aliases. It does NOT mean that
        // this peer aliases the target; no effective requester ID is assumed.
        if(peer.state==res::State::Shared) {++out.alias_affected;--out.unknown;}
        else if(peer.state==res::State::Declared && peer.unit_offset &&
                peer.platform==selected.platform) {
            --out.unknown;
            if(peer.unit_offset==selected.unit_offset)++out.same;
            else ++out.different;
        }
    }
    if(seen!=out.peers)return {}; // defensive: never publish partial comparisons
    if(!out.unknown&&!out.alias_affected)out.state=State::Compared;
    // A unit is an offset in the same validated firmware snapshot. Same
    // or different units do not establish ACS, isolation or DMA authority.
    return out;
}
}
