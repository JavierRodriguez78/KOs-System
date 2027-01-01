#pragma once
#include <drivers/gpu/native_root_check.hpp>
#include "test_native_static_root.hpp"
namespace root_cross_tests {
namespace c=kos::drivers::gpu::native_root_check;
namespace pci=c::pci;
namespace root=c::root;
namespace sr=c::sr;
namespace ec=c::mcfg;
using namespace kos::common;
inline void Run() {
    auto roots=static_root_tests::Read(static_root_tests::Scope(static_root_tests::Device()));
    assert(roots.state==sr::State::Declared);
    pci::BridgeTable bridges{};
    pci::Device dev{};dev.vendor=0x10de;dev.device=0x2182;dev.memory_enabled=true;
    dev.bars[0]={pci::BarKind::Mem32,0x80000000,false};
    pci::EaEvidence ea{};ea.state=pci::EaState::Declared;
    ea.bars[0]={pci::EaBarState::Candidate,0x80000000,4096};
    pci::ConflictEvidence peers{};
    ec::Evidence m{};m.state=ec::State::Advertised;m.count=1;m.entries[0]={0xb0000000,0xb1000000,0,0,15};
    bool available=true,ram=false;uint64_t seen=0,length=0;
    auto read=[&](uint64_t first,uint64_t size){seen=first;length=size;return ram;};
    kos::boot::Exclusion result=kos::boot::Exclusion::Clear;
    uint64_t boot_seen=0,boot_size=0;
    auto boot=[&](uint64_t first,uint64_t size){boot_seen=first;boot_size=size;return result;};
    auto check=[&](){return c::Check(roots,bridges,dev,ea,peers,m,available,read,boot,0);};
    assert(check()==c::State::Consistent&&seen==0x80000000&&length==4096);
    auto s=c::Inspect(roots,bridges,dev,ea,peers,m,true,read,boot);
    assert(s.memory==1&&s.consistent==1&&!s.denied&&!s.extent_unknown&&!s.root_unknown);
    assert(c::Check(roots,bridges,dev,ea,peers,m,true,read,boot,1)==c::State::NotMemory);
    roots.state=sr::State::Unsupported;seen=0;
    assert(check()==c::State::RootUnknown&&!seen);roots.state=sr::State::Declared;
    ea.bars[0].state=pci::EaBarState::NoEntry;assert(check()==c::State::ExtentUnknown);
    ea.bars[0].state=pci::EaBarState::Candidate;
    dev.memory_enabled=false;assert(check()==c::State::Disabled);dev.memory_enabled=true;
    dev.bus=1;assert(check()==c::State::RouteDenied);
    pci::Bridge b{0,1,0,1,2,true,{pci::WindowState::Declared,0x80000000,0x80000fff},{}};
    b.resources=pci::DecodeBridgeResources(0,0,0);
    bridges.Add(b);peers.other_headers=1;assert(check()==c::State::Consistent);
    peers.other_headers=2;assert(check()==c::State::PeerUnknown);peers.other_headers=1;
    bridges.entries[0].resources=pci::DecodeBridgeResources(0x80000000,0,0);
    assert(check()==c::State::PeerConflict);
    bridges.entries[0].resources=pci::DecodeBridgeResources(0x90000000,0,0);
    assert(check()==c::State::PeerUnknown);
    bridges.entries[0].resources=pci::DecodeBridgeResources(0,0,0x80000800);
    assert(check()==c::State::PeerConflict);
    bridges.entries[0].resources=pci::DecodeBridgeResources(0,0,0x90000800);
    assert(check()==c::State::PeerUnknown);
    bridges.entries[0].resources={};assert(check()==c::State::PeerUnknown);
    bridges.entries[0].resources=b.resources;assert(check()==c::State::Consistent);
    bridges.entries[0].prefetch=b.memory;assert(check()==c::State::RouteDenied);
    bridges.entries[0].prefetch={};assert(check()==c::State::Consistent);
    bridges.entries[0].subordinate=16;assert(check()==c::State::RouteDenied);
    bridges.entries[0].subordinate=2;dev.bus=0;assert(check()==c::State::RouteDenied);bridges=pci::BridgeTable{};peers.other_headers=0;
    peers.other_headers=1;assert(check()==c::State::PeerUnknown);peers.other_headers=0;
    // Reject a conflict on the translated *host* address, even when the
    // bus address does not overlap RAM/ECAM.
    auto bytes=root_resource_tests::Bus(0,15);
    root_resource_tests::Add(bytes,4,0,1,0x80000000,0x80000fff,4096,0x10000000);
    roots.entries[0].resource=root_resource_tests::Read(bytes);
    assert(check()==c::State::Consistent&&seen==0x90000000&&length==4096);
    assert(boot_seen==0x90000000&&boot_size==4096);
    result=kos::boot::Exclusion::Unknown;assert(check()==c::State::BootUnknown);
    s=c::Inspect(roots,bridges,dev,ea,peers,m,true,read,boot);
    assert(s.denied==1&&s.boot_unknown==1&&!s.consistent&&!s.boot_overlap);
    result=kos::boot::Exclusion::Overlap;assert(check()==c::State::BootOverlap);
    s=c::Inspect(roots,bridges,dev,ea,peers,m,true,read,boot);
    assert(s.denied==1&&s.boot_overlap==1&&!s.consistent&&!s.boot_unknown);
    result=kos::boot::Exclusion::Clear;
    m.state=ec::State::Incomplete;assert(check()==c::State::EcamUnknown);
    m.entries[0]={0x90000000,0x91000000,0,0,15};assert(check()==c::State::EcamOverlap);
    m.state=ec::State::Advertised;m.entries[0]={0xb0000000,0xb1000000,0,0,15};
    available=false;assert(check()==c::State::RamUnknown);available=true;
    ram=true;assert(check()==c::State::RamOverlap);ram=false;
    peers.same_page=1;assert(check()==c::State::PeerConflict);peers.same_page=0;
    peers.ea_hit=1;assert(check()==c::State::PeerConflict);peers.ea_hit=0;
    peers.incomplete=true;assert(check()==c::State::PeerUnknown);peers.incomplete=false;
    peers.unknown=1;assert(check()==c::State::PeerUnknown);peers.unknown=0;
    peers.rom_unknown=1;assert(check()==c::State::PeerUnknown);
    peers.rom_hits=1;assert(check()==c::State::PeerConflict);
    peers.rom_hits=0;peers.rom_unknown=0;
    dev.bars[2]={pci::BarKind::Mem32,0x80000000,false};
    assert(check()==c::State::PeerConflict);
    dev.bars[2].base=0xa0000000;assert(check()==c::State::PeerUnknown);
    dev.bars[2]={};dev.bars[0].prefetchable=true;assert(check()==c::State::TranslationDenied);
    dev.bars[0].prefetchable=false;ea.bars[0].size=8192;assert(check()==c::State::TranslationDenied);
    ea.bars[0].size=4096;m.count=ec::MaxAllocations+1;assert(check()==c::State::EcamUnknown);
    m.count=1;roots.count=sr::MaxRoots+1;assert(check()==c::State::RootUnknown);
    puts("PCI root cross-check: translated whole extent, bridge, ECAM/RAM and peer denial PASS (not authority)");
}
}
