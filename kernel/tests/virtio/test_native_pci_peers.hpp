#pragma once
#include <drivers/gpu/native_pci_peers.hpp>
#include <cassert>

namespace peer_tests {
using namespace kos::drivers::gpu::native_pci;
inline Device DeviceAt(uint8_t bus,uint8_t slot,uint8_t fn,bool master=false) {
    Device d{};d.vendor=0x1234;d.device=0x5678;d.bus=bus;d.slot=slot;d.function=fn;
    d.subsystem_vendor=0xabcd;d.subsystem_device=1;d.revision=2;d.bus_master=master;
    return d;
}
inline void Incomplete(const PeerEvidence& e) {
    assert(e.state==PeerState::Incomplete&&!e.functions&&!e.same_slot&&!e.same_bus&&
           !e.common_bridge&&!e.other_path&&!e.shared_master);
}
inline void Run() {
    BridgeTable bridges{};
    bridges.Add({0,1,0,1,4,true,{},{}});
    bridges.Add({1,1,0,2,2,true,{},{}});
    bridges.Add({1,2,0,3,4,true,{},{}});
    bridges.Add({0,2,0,5,5,true,{},{}});
    auto gpu=DeviceAt(2,0,0);
    EndpointTable endpoints{};
    for(unsigned i=0;i<bridges.count;++i)endpoints.OtherHeader();
    endpoints.Add(DeviceAt(3,0,0,true),{}); // sibling behind a common bridge
    endpoints.Add(DeviceAt(2,0,1,true),{}); // same slot
    endpoints.Add(DeviceAt(0,4,0,true),{}); // root, not in target path
    endpoints.Add(DeviceAt(2,1,0),{});     // same bus
    endpoints.Add(DeviceAt(5,0,0,true),{});// distinct downstream branch
    endpoints.Add(gpu,{});                 // enumeration order irrelevant
    auto r=InspectPeers(endpoints,bridges,gpu);
    assert(r.state==PeerState::SharedPath&&r.functions==5&&r.same_slot==1&&r.same_bus==1&&
           r.common_bridge==1&&r.other_path==2&&r.shared_master==2);
    // Root-bus same-slot versus same bus, others still not isolation evidence.
    auto root=DeviceAt(0,4,0,true);
    endpoints.Add(DeviceAt(0,4,2,true),{});
    endpoints.Add(DeviceAt(0,7,0),{});
    r=InspectPeers(endpoints,bridges,root);
    assert(r.state==PeerState::SharedPath&&r.functions==7&&r.same_slot==1&&
           r.same_bus==1&&!r.common_bridge&&r.other_path==5&&r.shared_master==1);
    // No observed peers or no common path must never be treated as isolated.
    EndpointTable alone{};BridgeTable no_bridges{};
    auto only=DeviceAt(0,4,0);
    alone.Add(only,{});
    r=InspectPeers(alone,no_bridges,only);
    assert(r.state==PeerState::NoSharedPathObserved&&!r.functions);
    EndpointTable separate{};
    for(unsigned i=0;i<bridges.count;++i)separate.OtherHeader();
    separate.Add(gpu,{});separate.Add(DeviceAt(5,0,0,true),{});
    r=InspectPeers(separate,bridges,gpu);
    assert(r.state==PeerState::NoSharedPathObserved&&r.functions==1&&r.other_path==1&&!r.shared_master);

    auto bad=endpoints;bad.Reject();Incomplete(InspectPeers(bad,bridges,gpu));
    bad=endpoints;bad.OtherHeader();Incomplete(InspectPeers(bad,bridges,gpu));
    bad=endpoints;bad.Add(DeviceAt(6,0,0),{});Incomplete(InspectPeers(bad,bridges,gpu));
    bad=endpoints;bad.Add(DeviceAt(1,1,0),{});Incomplete(InspectPeers(bad,bridges,gpu)); // bridge BDF overlaps
    bad=endpoints;bad.Add(gpu,{});Incomplete(InspectPeers(bad,bridges,gpu));
    bad=endpoints;bad.count=EndpointLimit+1;Incomplete(InspectPeers(bad,bridges,gpu));
    bad=endpoints;bad.entries[1].device.slot=32;Incomplete(InspectPeers(bad,bridges,gpu));
    bad=endpoints;bad.entries[1]=bad.entries[0];Incomplete(InspectPeers(bad,bridges,gpu));
    auto mismatch=gpu;mismatch.bus_master=true;Incomplete(InspectPeers(endpoints,bridges,mismatch));
    mismatch=gpu;mismatch.subsystem_device=2;Incomplete(InspectPeers(endpoints,bridges,mismatch));
    mismatch=gpu;mismatch.revision=9;Incomplete(InspectPeers(endpoints,bridges,mismatch));
    mismatch=gpu;mismatch.base_class=3;Incomplete(InspectPeers(endpoints,bridges,mismatch));
    mismatch=gpu;mismatch.function=7;Incomplete(InspectPeers(endpoints,bridges,mismatch));
    auto broken=bridges;broken.Reject();Incomplete(InspectPeers(endpoints,broken,gpu));
    broken=bridges;broken.entries[3].secondary=2;Incomplete(InspectPeers(endpoints,broken,gpu));
    broken=bridges;broken.count=BridgeLimit+1;Incomplete(InspectPeers(endpoints,broken,gpu));
    broken=bridges;broken.entries[3].slot=32;Incomplete(InspectPeers(endpoints,broken,gpu));
    // Full inventory cap: 127 peers, then truncation denies all counts.
    EndpointTable full{};full.Add(only,{});
    for(unsigned i=0;i<EndpointLimit-1;++i) {
        const auto d=DeviceAt(0,uint8_t(8+i/8),uint8_t(i%8),true);
        full.Add(d,{});
    }
    r=InspectPeers(full,no_bridges,only);
    assert(r.state==PeerState::SharedPath&&r.functions==EndpointLimit-1&&
           r.same_bus==EndpointLimit-1&&r.shared_master==EndpointLimit-1);
    full.Add(DeviceAt(0,31,0),{});Incomplete(InspectPeers(full,no_bridges,only));
}
}
