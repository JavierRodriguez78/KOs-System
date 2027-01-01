#pragma once
#include <drivers/gpu/native_pci_bridge.hpp>
#include <drivers/gpu/native_pci_conflicts.hpp>

namespace kos::drivers::gpu::native_pci {

// Conventional segment-zero boot declarations, not an isolation group.
// Extended capabilities (especially PCIe ACS), ARI, SR-IOV, root complex
// routing and IOMMU policy are NOT inspected. Even no observed shared path
// is not evidence that transactions must traverse a remapping unit.
enum class PeerState : uint8_t { Incomplete, SharedPath, NoSharedPathObserved };
struct PeerEvidence {
    PeerState state=PeerState::Incomplete;
    unsigned functions=0,same_slot=0,same_bus=0,common_bridge=0,other_path=0,shared_master=0;
};
inline const char* PeerName(PeerState state) {
    switch(state) {
        case PeerState::Incomplete:return "incomplete";
        case PeerState::SharedPath:return "shared-path";
        case PeerState::NoSharedPathObserved:return "no-shared-path-observed";
    }
    return "incomplete";
}
inline bool PeerIdentity(const Device& a,const Device& b) {
    return SameFunction(a,b)&&a.vendor==b.vendor&&a.device==b.device&&
        a.subsystem_vendor==b.subsystem_vendor&&a.subsystem_device==b.subsystem_device&&
        a.revision==b.revision&&a.subclass==b.subclass&&a.interface_id==b.interface_id&&
        a.memory_enabled==b.memory_enabled&&a.bus_master==b.bus_master;
}
inline bool PeerValid(const Device& d) {
    return d.vendor&&d.vendor!=0xffffu&&d.slot<32&&d.function<8;
}
inline bool PeerRouteValid(const BridgeRoute& route) {
    return route.state==RouteState::RootUnverified||route.state==RouteState::Routed;
}
inline bool CommonBridge(const BridgeRoute& a,const BridgeRoute& b) {
    for(unsigned i=0;i<a.depth;++i)
        for(unsigned j=0;j<b.depth;++j)
            if(a.indices[i]==b.indices[j])return true;
    return false;
}
inline PeerEvidence InspectPeers(const EndpointTable& endpoints,const BridgeTable& bridges,
                                const Device& target) {
    // Reject truncated snapshots, unknown header types and contradictory
    // bridge topology before interpreting any peer, including root-bus peers.
    if(!PeerValid(target)||endpoints.incomplete||bridges.incomplete||
       endpoints.count>EndpointLimit||bridges.count>BridgeLimit||
       endpoints.other_headers!=bridges.count)return {};
    for(unsigned i=0;i<bridges.count;++i) {
        const auto& b=bridges.entries[i];
        if(b.slot>=32||b.function>=8||b.secondary<=b.bus||b.subordinate<b.secondary||
           b.memory.state==WindowState::Invalid||b.prefetch.state==WindowState::Invalid)return {};
    }
    if(bridges.Topology()!=RouteState::RootUnverified)return {};
    const auto target_route=bridges.Trace(target.bus);
    if(!PeerRouteValid(target_route))return {};
    PeerEvidence r{};bool found=false;
    for(unsigned i=0;i<endpoints.count;++i) {
        const auto& peer=endpoints.entries[i].device;
        if(!PeerValid(peer))return {};
        for(unsigned j=0;j<i;++j)
            if(SameFunction(peer,endpoints.entries[j].device))return {};
        for(unsigned j=0;j<bridges.count;++j) {
            const auto& b=bridges.entries[j];
            if(peer.bus==b.bus&&peer.slot==b.slot&&peer.function==b.function)return {};
        }
        if(SameFunction(target,peer)) {
            if(found||!PeerIdentity(target,peer))return {};
            found=true;continue;
        }
        const auto route=bridges.Trace(peer.bus);
        if(!PeerRouteValid(route))return {};
        ++r.functions;
        // Mutually exclusive conservative observations. Same-slot peers
        // may share internal paths even when they have distinct requester IDs.
        bool shared=true;
        if(peer.bus==target.bus&&peer.slot==target.slot)++r.same_slot;
        else if(peer.bus==target.bus)++r.same_bus;
        else if(CommonBridge(target_route,route))++r.common_bridge;
        else {++r.other_path;shared=false;}
        if(shared&&peer.bus_master)++r.shared_master;
    }
    if(!found)return {};
    r.state=r.same_slot||r.same_bus||r.common_bridge?
        PeerState::SharedPath:PeerState::NoSharedPathObserved;
    return r;
}
}
