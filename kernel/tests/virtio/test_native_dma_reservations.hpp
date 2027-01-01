#pragma once
#include <drivers/gpu/native_dma_reservations.hpp>
#include "test_native_iommu_amd_requester.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
namespace dma_reservation_tests {
namespace res=kos::drivers::gpu::native_dma_reservations;
namespace fw=res::fw;
namespace pci=res::pci;
using namespace kos::common;
using Blob=std::vector<uint8_t>;
inline void Put(Blob& v,unsigned at,uint64_t value,unsigned n) {
    for(unsigned i=0;i<n;++i)v.at(at+i)=uint8_t(value>>(i*8));
}
template<class Snapshot>
void Table(Snapshot& s,const char* signature,const std::vector<Blob>& records) {
    Blob b(48);std::memcpy(b.data(),signature,4);b[8]=1;
    if(signature[0]=='D')b[36]=47;
    for(const auto& record:records)b.insert(b.end(),record.begin(),record.end());
    assert(b.size()<=fw::MaxTable);Put(b,4,b.size(),4);
    uint8_t sum=0;for(auto v:b)sum=uint8_t(sum+v);b[9]=uint8_t(0-sum);
    s.length=b.size();std::memcpy(s.bytes,b.data(),b.size());
}
inline Blob Scope(uint8_t slot=1) {return {1,8,0,0,0,0,slot,0};}
inline Blob Drhd(bool all=false,uint64_t base=0xfed90000,Blob scope=Scope()) {
    if(all)scope.clear();
    Blob v(16+scope.size());v[4]=all?1:0;Put(v,2,v.size(),2);Put(v,8,base,8);
    std::copy(scope.begin(),scope.end(),v.begin()+16);return v;
}
inline Blob Rmrr(uint64_t first,uint64_t last,Blob scope=Scope()) {
    Blob v(24+scope.size());Put(v,0,1,2);Put(v,2,v.size(),2);Put(v,8,first,8);Put(v,16,last,8);
    std::copy(scope.begin(),scope.end(),v.begin()+24);return v;
}
inline void Denied(const res::Evidence& e,res::State s) {
    assert(e.state==s&&!e.records&&!e.count&&!e.unit_offset);
    assert(e.Check({0x200000,4096},{0x400000,4096},0xffffffffu)==res::Overlap::Unknown);
}
inline void Run() {
    namespace a=ivrs_tests;
    using S=res::State;using O=res::Overlap;
    fw::DmarSnapshot ds{};fw::IvrsSnapshot is{};
    fw::Result r{};r.state=fw::State::Advertised;r.dmar=true;
    pci::BridgeTable topology{};pci::Device d{};d.bus=0;d.slot=1;d.function=0;
    auto intel=[&](const std::vector<Blob>& b) {
        Table(ds,"DMAR",b);return res::Inspect(r,ds,is,topology,d);
    };
    auto e=intel({Drhd(true),Drhd(false,0xfeda0000),Rmrr(0x301000,0x302fff),
                  Rmrr(0x300000,0x301fff),Rmrr(0x303000,0x303fff),
                  Rmrr(0xfffffffffffff000ull,~uint64_t(0)),Rmrr(0x500000,0x500fff,Scope(2))});
    assert(e.state==S::Declared&&e.platform==res::Platform::Intel&&e.requester==8);
    assert(e.unit_offset==64&&e.records==4&&e.count==2);
    assert(e.ranges[0].first==0x300000&&e.ranges[0].last==0x303fff);
    assert(e.ranges[1].first==0xfffffffffffff000ull&&e.ranges[1].last==~uint64_t(0));
    assert(e.Check({0x200000,4096},{0x400000,4096},0xffffffffu)==O::NoDeclaredOverlap);
    assert(e.Check({0x303000,4096},{0x400000,4096},0xffffffffu)==O::Conflict);
    assert(e.Check({0x200000,4096},{0x300000,4096},0xffffffffu)==O::Conflict);
    assert(e.Check({0x2ff000,8192},{0x400000,8192},0xffffffffu)==O::Conflict);
    assert(e.Check({0x200000,4096},{0xfffffffffffff000ull,4096},~uint64_t(0))==O::Conflict);
    assert(e.Check({0x200000,4096},{0x400000,8192},0xffffffffu)==O::Unknown);
    assert(e.Check({0x100000000ull,4096},{0x400000,4096},~uint64_t(0))==O::Unknown);
    assert(e.Check({0x200001,4096},{0x400000,4096},0xffffffffu)==O::Unknown);
    e=intel({Drhd(true)});assert(e.state==S::Declared&&e.unit_offset==48&&!e.count);
    Denied(intel({Drhd(false,0xfed90000,Scope(2))}),S::Unassigned);
    Denied(intel({Drhd(),Drhd(false,0xfeda0000)}),S::Ambiguous);
    Denied(intel({Drhd(),{2,0,4,0}}),S::Unsupported);
    auto special=Scope();special[0]=3;special[5]=255;
    auto special_unit=Drhd();special_unit.insert(special_unit.end(),special.begin(),special.end());
    Put(special_unit,2,special_unit.size(),2);
    Denied(intel({special_unit}),S::Incomplete);
    Denied(intel({Drhd(),Rmrr(0x200001,0x200fff)}),S::Incomplete);
    std::vector<Blob> many{Drhd()};
    for(unsigned i=0;i<res::MaxRanges+1;++i)many.push_back(Rmrr(0x100000+8192*i,0x100fff+8192*i));
    Denied(intel(many),S::Incomplete);
    e=intel({Drhd(),Rmrr(0x200000,0x200fff)});assert(e.count==1);
    ds.bytes[9]^=1;Denied(res::Inspect(r,ds,is,topology,d),S::Incomplete);
    // AMD: same direct requester, all/select/range records, disallow shared IDs.
    r.dmar=false;r.ivrs=true;
    const auto unit=a::Unit(0x10,0x10,0,0xfed80000,{a::Entry(2,8)});
    auto amd=[&](const std::vector<Blob>& b){Table(is,"IVRS",b);return res::Inspect(r,ds,is,topology,d);};
    e=amd({unit,a::Region(0x20,0,0,0x400000,4096),
               a::Region(0x21,8,0,0x401000,4096),
               a::Region(0x22,7,9,0x500000,4096),
               a::Region(0x21,9,0,0x600000,4096)});
    assert(e.state==S::Declared&&e.platform==res::Platform::Amd&&e.requester==8&&e.unit_offset==48);
    assert(e.records==3&&e.count==2&&e.ranges[0].first==0x400000&&e.ranges[0].last==0x401fff);
    assert(e.Check({0x401000,4096},{0x200000,4096},0xffffffffu)==O::Conflict);
    assert(e.Check({0x200000,4096},{0x500000,4096},0xffffffffu)==O::Conflict);
    assert(e.Check({0x200000,4096},{0x600000,4096},0xffffffffu)==O::NoDeclaredOverlap);
    Denied(amd({a::Unit(0x10,0x10,0,0xfed80000,{a::Entry(0x42,8,9),a::Entry(2,9)})}),S::Shared);
    Denied(amd({a::Unit(0x10,0x10,0,0xfed80000,{a::Entry(2,8),a::Entry(0x42,9,8)})}),S::Shared);
    Denied(amd({unit,a::Region(0x21,8,0,0xfffffffffffff000ull,8192)}),S::Incomplete);
    e=amd({unit});assert(e.state==S::Declared&&!e.count);
    is.bytes[9]^=1;Denied(res::Inspect(r,ds,is,topology,d),S::Incomplete);
    r.dmar=true;Denied(res::Inspect(r,ds,is,topology,d),S::Unsupported);
    r.state=fw::State::Incomplete;Denied(res::Inspect(r,ds,is,topology,d),S::Unavailable);
    // Check normalized union against an independent page bitmap.
    uint32_t seed=0x301d00d;
    auto rand=[&](){seed=seed*1664525u+1013904223u;return seed;};
    for(unsigned k=0;k<1000;++k) {
        res::Evidence u{};bool bitmap[128]{};
        for(unsigned j=0;j<60;++j) {
            unsigned lo=rand()%128,hi=rand()%128;if(lo>hi){auto tmp=lo;lo=hi;hi=tmp;}
            assert(u.Add(uint64_t(lo)*4096,uint64_t(hi)*4096+4095));
            for(unsigned p=lo;p<=hi;++p)bitmap[p]=true;
        }
        assert(u.records==60);
        for(unsigned j=1;j<u.count;++j)assert(u.ranges[j-1].last+1<u.ranges[j].first);
        for(unsigned p=0;p<128;++p) {
            bool found=false;for(unsigned i=0;i<u.count;++i)
                found|=u.ranges[i].first<=uint64_t(p)*4096&&uint64_t(p)*4096<=u.ranges[i].last;
            assert(found==bitmap[p]);
        }
    }
    std::puts("DMA requester reservations: Intel/AMD exact unit, normalized ranges, physical/bus overlap and shared/unknown denial PASS (not authority)");
}
}
