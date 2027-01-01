#pragma once
#include <drivers/gpu/native_dma_peer_units.hpp>
#include "test_native_dma_reservations.hpp"
#include "test_native_pci_peers.hpp"

namespace dma_peer_unit_tests {
namespace units=kos::drivers::gpu::native_dma_peer_units;
namespace fixture=dma_reservation_tests;
namespace a=ivrs_tests;
namespace pci=units::pci;
namespace fw=units::fw;
using S=units::State;
using R=units::res::State;
inline void Check(const units::Evidence& e,S state,R target,unsigned count,
                  unsigned same,unsigned different,unsigned alias,unsigned unknown) {
    assert(e.state==state&&e.target==target&&e.peers==count&&e.same==same&&
           e.different==different&&e.alias_affected==alias&&e.unknown==unknown);
    assert(e.peers==e.same+e.different+e.alias_affected+e.unknown);
}
inline void Run() {
    fw::DmarSnapshot ds{};fw::IvrsSnapshot is{};
    fw::Result r{};r.state=fw::State::Advertised;r.dmar=true;
    pci::BridgeTable bridges{};
    bridges.Add({0,5,0,1,1,true,{},{}});
    auto gpu=peer_tests::DeviceAt(0,1,0);
    auto same=peer_tests::DeviceAt(0,1,1);
    auto other=peer_tests::DeviceAt(0,2,0);
    pci::EndpointTable endpoints{};
    endpoints.OtherHeader();
    endpoints.Add(other,{});endpoints.Add(gpu,{});endpoints.Add(same,{});
    endpoints.Add(peer_tests::DeviceAt(1,0,0),{}); // unrelated path
    auto inspect=[&](){return units::Inspect(r,ds,is,endpoints,bridges,gpu);};
    auto scope=fixture::Scope(1);scope[7]=1;
    auto both=fixture::Scope(1);both.insert(both.end(),scope.begin(),scope.end());
    fixture::Table(ds,"DMAR",{fixture::Drhd(false,0xfed90000,both),
                             fixture::Drhd(false,0xfeda0000,fixture::Scope(2))});
    Check(inspect(),S::Compared,R::Declared,2,1,1,0,0);
    fixture::Table(ds,"DMAR",{fixture::Drhd(true)});
    Check(inspect(),S::Compared,R::Declared,2,2,0,0,0);
    fixture::Table(ds,"DMAR",{fixture::Drhd(false,0xfed90000,both)});
    Check(inspect(),S::Incomplete,R::Declared,2,1,0,0,1);
    fixture::Table(ds,"DMAR",{fixture::Drhd(),fixture::Drhd(false,0xfeda0000)});
    Check(inspect(),S::Incomplete,R::Ambiguous,2,0,0,0,2);
    fixture::Table(ds,"DMAR",{fixture::Drhd(true)});
    ds.bytes[9]^=1;
    Check(inspect(),S::Incomplete,R::Incomplete,2,0,0,0,2);
    r.dmar=false;r.ivrs=true;
    const auto target_unit=a::Unit(0x10,0x10,0,0xfed80000,{a::Entry(2,8),a::Entry(2,9)});
    const auto other_unit=a::Unit(0x10,0x20,0,0xfed90000,{a::Entry(2,16)});
    fixture::Table(is,"IVRS",{target_unit,other_unit});
    Check(inspect(),S::Compared,R::Declared,2,1,1,0,0);
    // Peer has alias to a non-target requester; not a claim of sharing
    // the GPU RID, nor a positive unit classification.
    const auto alias_unit=a::Unit(0x10,0x20,0,0xfed90000,{a::Entry(0x42,16,17),a::Entry(2,17)});
    fixture::Table(is,"IVRS",{target_unit,alias_unit});
    Check(inspect(),S::Incomplete,R::Declared,2,1,0,1,0);
    const auto incoming=a::Unit(0x10,0x10,0,0xfed80000,{a::Entry(2,8),a::Entry(0x42,9,8)});
    fixture::Table(is,"IVRS",{incoming,other_unit});
    Check(inspect(),S::Incomplete,R::Shared,2,0,0,0,2);
    r.dmar=true;
    Check(inspect(),S::Incomplete,R::Unsupported,2,0,0,0,2);
    r.state=fw::State::Absent;
    Check(inspect(),S::Unavailable,R::Unavailable,2,0,0,0,2);
    endpoints.Add(gpu,{});
    Check(inspect(),S::Incomplete,R::Unavailable,0,0,0,0,0);
    r.state=fw::State::Advertised;r.dmar=true;r.ivrs=false;
    fixture::Table(ds,"DMAR",{fixture::Drhd(true)});
    bridges={};endpoints=pci::EndpointTable{};endpoints.Add(gpu,{});
    Check(inspect(),S::Compared,R::Declared,0,0,0,0,0);
    for(unsigned i=0;i<units::MaxPeers;++i)endpoints.Add(peer_tests::DeviceAt(0,kos::common::uint8_t(i+2),0),{});
    Check(inspect(),S::Compared,R::Declared,16,16,0,0,0);
    endpoints.Add(peer_tests::DeviceAt(0,20,0),{});
    Check(inspect(),S::BudgetExceeded,R::Unavailable,17,0,0,0,17);
    // Common bridge path invokes comparison, distinct root branch does not.
    bridges={};endpoints=pci::EndpointTable{};
    bridges.Add({0,1,0,1,3,true,{},{}});
    bridges.Add({1,1,0,2,2,true,{},{}});
    bridges.Add({1,2,0,3,3,true,{},{}});
    for(unsigned i=0;i<bridges.count;++i)endpoints.OtherHeader();
    gpu=peer_tests::DeviceAt(2,0,0);
    endpoints.Add(gpu,{});endpoints.Add(peer_tests::DeviceAt(3,0,0),{});
    endpoints.Add(peer_tests::DeviceAt(0,6,0),{});
    Check(inspect(),S::Compared,R::Declared,1,1,0,0,0);
    std::puts("DMA peer units: Intel/AMD same/different, alias/unknown, topology and bounded comparison PASS (not isolation authority)");
}
}
