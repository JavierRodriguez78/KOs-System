#pragma once
#include <drivers/gpu/native_iommu_amd_requester.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include <initializer_list>
#include <algorithm>
namespace ivrs_tests {
using namespace kos::drivers::gpu::iommu_firmware;
namespace pci=kos::drivers::gpu::native_pci;
using Blob=std::vector<uint8_t>;
inline void Put(Blob& v,unsigned at,uint64_t value,unsigned n) {
    for(unsigned i=0;i<n;++i) v.at(at+i)=uint8_t(value>>(i*8));
}
inline Blob Entry(uint8_t type,uint16_t id,uint16_t used=0) {
    Blob e(type<0x40?4:8);e[0]=type;Put(e,1,id,2);
    if(type==0x42 || type==0x43 || type==0x48) Put(e,5,used,2);
    if(type==0x48) e[7]=1;
    return e;
}
inline Blob Unit(uint8_t type,uint16_t id,uint16_t segment,uint64_t base,std::initializer_list<Blob> entries) {
    Blob v(type==0x10?24:40);v[0]=type;Put(v,4,id,2);Put(v,8,base,8);Put(v,16,segment,2);
    for(const auto& e:entries) v.insert(v.end(),e.begin(),e.end());
    Put(v,2,v.size(),2);return v;
}
inline Blob Region(uint8_t type,uint16_t first,uint16_t last,uint64_t base,uint64_t size) {
    Blob v(32);v[0]=type;v[1]=7;Put(v,2,32,2);Put(v,4,first,2);Put(v,6,last,2);
    Put(v,16,base,8);Put(v,24,size,8);return v;
}
inline void Run() {
    IvrsSnapshot snap{};
    Result result{};result.state=State::Advertised;result.ivrs=true;
    pci::Device d{};d.bus=1;d.slot=3;d.function=1;
    pci::BridgeTable topology;topology.Add({0,5,0,1,1,true,{},{}});
    constexpr uint16_t rid=0x119,alias=0x120;
    const auto select=Entry(2,rid), other=Entry(2,rid-1), all=Entry(1,0);
    const auto u=Unit(0x10,0x10,0,0xfed80000,{select});
    const auto fallback=Unit(0x10,0x20,0,0xfed90000,{all});
    auto inspect=[&](std::initializer_list<Blob> records,const pci::BridgeTable& bridges) {
        Blob t(48);std::memcpy(t.data(),"IVRS",4);t[8]=1;
        for(const auto& record:records) t.insert(t.end(),record.begin(),record.end());
        Put(t,4,t.size(),4);uint8_t sum=0;for(auto v:t) sum=uint8_t(sum+v);t[9]=uint8_t(0-sum);
        snap.length=t.size();std::memcpy(snap.bytes,t.data(),t.size());
        return AmdRequester(result,snap,bridges,d);
    };
    auto r=inspect({u,Region(0x21,rid,0,0x200000,0x1000),
                    Region(0x22,rid-2,rid+2,0x100000000ull,0x1000),
                    Region(0x21,rid-1,0,0x500000,0x1000)},topology);
    assert(r.state==AmdRequesterState::Explicit && r.reserved==2 && r.above4g==1);
    assert(inspect({Unit(0x11,0x10,0,0xfed80000,{Entry(3,0x110),Entry(4,0x11f)})},topology).state==AmdRequesterState::Explicit);
    assert(inspect({Unit(0x40,0x10,0,0xfed80000,{Entry(0x46,rid)})},topology).state==AmdRequesterState::Explicit);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{other}),fallback},topology).state==AmdRequesterState::All);
    assert(inspect({fallback,u},topology).state==AmdRequesterState::Explicit);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{other})},topology).state==AmdRequesterState::Unassigned);
    r=inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(0x42,rid,alias),Entry(2,alias)}),
               Region(0x21,alias,0,0x900000,0x1000),Region(0x20,0,0,0x800000,0x1000)},topology);
    assert(r.state==AmdRequesterState::Alias && r.reserved==2);
    r=inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(0x43,0x110,alias),Entry(4,0x11f),Entry(2,alias)})},topology);
    assert(r.state==AmdRequesterState::Alias);
    r=inspect({Unit(0x10,0x10,0,0xfed80000,{select,Entry(0x42,rid-1,rid)})},topology);
    assert(r.state==AmdRequesterState::Explicit && r.incoming_aliases==1);
    // Incoming aliases must be valid in both directions. Counts remain
    // declaration counts, not source-ID counts or isolation evidence.
    const auto remote=Unit(0x10,0x20,0,0xfed90000,{Entry(0x42,rid-1,rid)});
    assert(inspect({u,remote},topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({remote},topology).state==AmdRequesterState::Incomplete);
    const auto conflicting=Unit(0x10,0x20,0,0xfed90000,{other});
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{select,Entry(0x42,rid-1,rid)}),
                    conflicting},topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,
                    {select,Entry(0x42,rid-1,rid),Entry(0x42,rid-2,rid-1)})},
                    topology).state==AmdRequesterState::Incomplete);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,
                    {select,Entry(0x43,0x100,rid),Entry(4,0x10f)})},
                    topology).incoming_aliases==1);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,
                    {select,Entry(0x43,0x100,rid),Entry(4,0x110)})},
                    topology).state==AmdRequesterState::Incomplete);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,
                    {select,Entry(0x43,0xfff0,rid),Entry(4,0xffff)})},
                    topology).incoming_aliases==1);
    // A partially overlapping range also makes the source ambiguous.
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,
                    {select,Entry(0x43,0x100,rid),Entry(4,0x107),
                     Entry(0x43,0x104,rid),Entry(4,0x10b)})},
                    topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,
                    {Entry(0x42,rid,alias),Entry(0x42,alias,rid)})},
                    topology).state==AmdRequesterState::Incomplete);
    r=inspect({Unit(0x10,0x10,0,0xfed80000,
                    {all,Entry(0x42,rid-1,rid)})},topology);
    assert(r.state==AmdRequesterState::All && r.incoming_aliases==1);
    // Query a source whose destination also has a contradictory source.
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(0x42,rid,alias),Entry(2,alias)}),
                    Unit(0x10,0x20,0,0xfed90000,{Entry(0x42,rid-1,alias)})},
                    topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,
                    {Entry(0x42,rid,alias),Entry(2,alias),
                     Entry(0x43,0x100,alias),Entry(4,0x10f)})},
                    topology).state==AmdRequesterState::Incomplete);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(0x42,rid,alias)}),
                    Unit(0x10,0x20,0,0xfed90000,{Entry(2,alias)})},topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(0x42,rid,alias),Entry(0x42,alias,0x130),Entry(2,0x130)})},topology).state==AmdRequesterState::Incomplete);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(0x42,rid,rid)})},topology).state==AmdRequesterState::Incomplete);
    assert(inspect({u,Unit(0x10,0x20,0,0xfed90000,{select})},topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({u,Unit(0x11,0x10,0,0xfed80000,{select})},topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({fallback,Unit(0x10,0x30,0,0xfedb0000,{all})},topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(3,0x110)})},topology).state==AmdRequesterState::Incomplete);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(4,0x11f)})},topology).state==AmdRequesterState::Incomplete);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(3,0x120),Entry(4,0x110)})},topology).state==AmdRequesterState::Incomplete);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(5,rid)})},topology).state==AmdRequesterState::Incomplete);
    assert(inspect({Unit(0x10,0x10,0,0xfed80000,{Entry(0x48,0,rid)})},topology).state==AmdRequesterState::Ambiguous);
    assert(inspect({Unit(0x10,0x10,1,0xfed80000,{select})},topology).state==AmdRequesterState::Unassigned);
    assert(inspect({u,Region(0x21,rid,0,0xfffffffffffff000ull,0x2000)},topology).state==AmdRequesterState::Incomplete);
    assert(inspect({u,Region(0x21,rid,0,0x200000,0)},topology).state==AmdRequesterState::Incomplete);
    assert(inspect({u,Region(0x22,rid+1,rid,0x200000,0x1000)},topology).state==AmdRequesterState::Incomplete);
    auto bad=topology;bad.Reject();assert(inspect({u},bad).state==AmdRequesterState::Incomplete);
    r=inspect({u},topology);assert(r.state==AmdRequesterState::Explicit);
    snap.bytes[9]^=1;assert(AmdRequester(result,snap,topology,d).state==AmdRequesterState::Incomplete);
    result.dmar=true;assert(AmdRequester(result,snap,topology,d).state==AmdRequesterState::Unsupported);
    result.state=State::Incomplete;assert(AmdRequester(result,snap,topology,d).state==AmdRequesterState::Unavailable);
    std::puts("AMD IVRS requester: select, range, alias, bounded incoming cohorts, shared IDs, IVMD, ambiguous/incomplete evidence PASS");
}
}
