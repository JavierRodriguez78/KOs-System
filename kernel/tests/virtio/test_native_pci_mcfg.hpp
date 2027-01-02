#pragma once
#include <drivers/gpu/native_pci_mcfg.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include <initializer_list>
namespace mcfg_tests {
namespace mcfg=kos::drivers::gpu::native_mcfg;
namespace acpi=kos::drivers::gpu::iommu_firmware;
using namespace mcfg;
using Blob=std::vector<uint8_t>;
inline void Put(Blob& v,unsigned at,uint64_t data,unsigned n) {
    for(unsigned i=0;i<n;++i) v.at(at+i)=uint8_t(data>>(i*8));
}
inline void Fix(Blob& v) {
    Put(v,4,v.size(),4);v[9]=0;uint8_t sum=0;for(auto b:v) sum=uint8_t(sum+b);
    v[9]=uint8_t(0-sum);
}
inline Blob Table(const char* signature,unsigned size) {
    Blob b(size);std::memcpy(b.data(),signature,4);b[8]=1;Fix(b);return b;
}
inline Blob Entry(uint64_t base,uint16_t segment,uint8_t first,uint8_t last) {
    Blob e(16);Put(e,0,base,8);Put(e,8,segment,2);e[10]=first;e[11]=last;return e;
}
inline Blob Mcfg(std::initializer_list<Blob> entries) {
    auto t=Table("MCFG",44);
    for(const auto& e:entries) t.insert(t.end(),e.begin(),e.end());
    Fix(t);return t;
}
struct Reader:acpi::Reader {
    Blob root,mcfg,other;
    unsigned reads=0, root_reads=0, mcfg_reads=0, other_reads=0;
    uint64_t change_address=0, fail_address=0;
    unsigned change_on=0, fail_on=0;
    Blob changed;
    bool Read(uint64_t addr,uint8_t* out,uint32_t len) override {
        ++reads;assert(addr<0x100000 && len<=0x100000-addr); // no ECAM reads
        const Blob* b=addr==0x1000?&root:addr==0x2000?&mcfg:addr==0x3000?&other:nullptr;
        if(!b)return false;
        unsigned& calls=addr==0x1000?root_reads:addr==0x2000?mcfg_reads:other_reads;
        ++calls;
        if(addr==fail_address && calls>=fail_on)return false;
        if(addr==change_address && calls>=change_on)b=&changed;
        if(len>b->size())return false;
        std::memcpy(out,b->data(),len);return true;
    }
};
inline Reader Fixture(bool xsdt,Blob m,std::initializer_list<uint64_t> pointers) {
    Reader reader;reader.mcfg=m;reader.other=Table("FACP",36);
    const unsigned step=xsdt?8:4;reader.root=Table(xsdt?"XSDT":"RSDT",36+pointers.size()*step);
    unsigned at=36;
    for(uint64_t p:pointers) {Put(reader.root,at,p,step);at+=step;}
    Fix(reader.root);return reader;
}
inline void Run() {
    const auto a=Entry(0xe0000000,0,32,63), b=Entry(0x100000000ull,1,0,31);
    auto t=Mcfg({a,b});Evidence e{};
    assert(Decode(t.data(),t.size(),e));
    assert(e.count==2 && e.entries[0].first==0xe2000000ull && e.entries[0].end==0xe4000000ull);
    assert(e.Bus(0,0)==BusState::NotListed && e.Bus(0,32)==BusState::Listed && e.Bus(0,63)==BusState::Listed);
    assert(e.Bus(0,64)==BusState::NotListed && e.Bus(1,1)==BusState::Above4G);
    assert(e.Overlap(0xe2000000,4096)==OverlapState::Overlap);
    assert(e.Overlap(0xe1fff000,8192)==OverlapState::Overlap); // straddles the aperture
    assert(e.Overlap(0xe1fff000,4096)==OverlapState::NoDeclaredOverlap);
    assert(e.Overlap(0xe4000000,4096)==OverlapState::NoDeclaredOverlap);
    assert(e.Overlap(0x100000000ull,4096)==OverlapState::Overlap);
    assert(e.Overlap(~uint64_t(0)-7,16)==OverlapState::Unknown);
    assert(e.Overlap(1,0)==OverlapState::Unknown);
    auto bad=t;bad[9]^=1;assert(!Decode(bad.data(),bad.size(),e)&&!e.count);
    bad=t;bad[36]=1;Fix(bad);assert(!Decode(bad.data(),bad.size(),e));
    bad=t;bad[56]=1;Fix(bad);assert(!Decode(bad.data(),bad.size(),e));
    bad=Mcfg({a,Entry(0xd0000000,0,63,64)});assert(!Decode(bad.data(),bad.size(),e)); // bus collision
    bad=Mcfg({a,Entry(0xe2000000,1,0,0)});assert(!Decode(bad.data(),bad.size(),e)); // physical alias
    bad=Mcfg({Entry(0x100000,0,2,1)});assert(!Decode(bad.data(),bad.size(),e));
    bad=Mcfg({Entry(0x110000,0,0,0)});assert(!Decode(bad.data(),bad.size(),e));
    bad=Mcfg({Entry(0xfffffffffff00000ull,0,0,0)});assert(!Decode(bad.data(),bad.size(),e)); // endpoint wrap
    bad=Mcfg({});assert(!Decode(bad.data(),bad.size(),e));
    bad=Table("MCFG",44+65*16);assert(!Decode(bad.data(),bad.size(),e));
    bad=t;bad.pop_back();Fix(bad);assert(!Decode(bad.data(),bad.size(),e));
    uint8_t scratch[acpi::MaxTable];
    auto reader=Fixture(true,t,{0x2000,0x3000});
    e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
    assert(e.state==State::Advertised && e.count==2);
    reader=Fixture(false,t,{0x2000});
    e=mcfg::Discover(reader,{State::Advertised,0x1000,false},scratch,sizeof scratch);
    assert(e.state==State::Advertised && e.count==2);
    reader=Fixture(true,t,{0x3000});
    e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
    assert(e.state==State::Absent && !e.count && e.Overlap(0xe2000000,4096)==OverlapState::Unknown);
    reader=Fixture(true,t,{0x2000,0x4000});
    e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
    assert(e.state==State::Incomplete && e.count==2 && e.Overlap(0xe2000000,4096)==OverlapState::Overlap);
    assert(e.Bus(0,32)==BusState::Unknown && e.Overlap(0xe4000000,4096)==OverlapState::Unknown);
    reader=Fixture(true,t,{0x2000,0x2000});
    assert(mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch).state==State::Invalid);
    reader=Fixture(true,t,{0x2000,0x2010});
    assert(mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch).state==State::Invalid);
    reader=Fixture(true,t,{0x2000,0x3000});reader.other=t;
    assert(mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch).state==State::Invalid);
    reader=Fixture(true,t,{0x100000000ull});
    assert(mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch).state==State::Incomplete);
    reader=Fixture(true,t,{0x2000});reader.root[9]^=1;
    assert(mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch).state==State::Invalid);
    assert(mcfg::Discover(reader,{State::Advertised,0x100000000ull,true},scratch,sizeof scratch).state==State::Inaccessible);
    // A non-MCFG sibling's full extent cannot overlap another declared
    // sibling header, even when that sibling is inaccessible.
    for(bool reverse:{false,true}) {
        reader=reverse?Fixture(true,t,{0x2000,0x4000,0x3000}):
                       Fixture(true,t,{0x2000,0x3000,0x4000});
        Put(reader.other,4,0x1100,4);
        e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
        assert(e.state==State::Invalid && !e.count && reader.mcfg_reads==1);
    }
    reader=Fixture(true,t,{0x2000,0x3000});Put(reader.other,4,35,4);
    e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
    assert(e.state==State::Invalid && !e.count && reader.mcfg_reads==1);
    // Initial root header changes before the first full root read.
    reader=Fixture(true,t,{0x2000,0x3000});
    reader.changed=reader.root;reader.changed[10]=1;Fix(reader.changed);
    reader.change_address=0x1000;reader.change_on=2;
    e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
    assert(e.state==State::Invalid && !e.count && !reader.mcfg_reads);
    // A valid-checksum MCFG body with changed header metadata is not the
    // table observed in the directory.
    reader=Fixture(true,t,{0x2000,0x3000});
    reader.changed=t;reader.changed[10]=1;Fix(reader.changed);
    reader.change_address=0x2000;reader.change_on=2;
    e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
    assert(e.state==State::Invalid && !e.count);
    // Root reorder preserves the checksum but must not be accepted.
    reader=Fixture(true,t,{0x2000,0x3000});
    reader.changed=Fixture(true,t,{0x3000,0x2000}).root;
    reader.change_address=0x1000;reader.change_on=3;
    e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
    assert(e.state==State::Invalid && e.count==2);
    assert(e.Bus(0,32)==BusState::Unknown &&
           e.Overlap(0xe2000000,4096)==OverlapState::Overlap &&
           e.Overlap(0xe4000000,4096)==OverlapState::Unknown);
    // An unrelated sibling changes signature or extent during the capture.
    for(bool change_signature:{false,true}) {
        reader=Fixture(true,t,{0x2000,0x3000});
        reader.changed=change_signature?Table("APIC",36):Table("FACP",48);
        reader.change_address=0x3000;reader.change_on=2;
        e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
        assert(e.state==State::Invalid && e.count==2 &&
                e.Bus(0,32)==BusState::Unknown);
    }
    for(uint64_t address:{0x1000ull,0x2000ull,0x3000ull}) {
        reader=Fixture(true,t,{0x2000,0x3000});
        reader.fail_address=address;reader.fail_on=address==0x3000?2:3;
        e=mcfg::Discover(reader,{State::Advertised,0x1000,true},scratch,sizeof scratch);
        assert(e.state==State::Incomplete && e.count==2 &&
               e.Overlap(0xe2000000,4096)==OverlapState::Overlap);
    }
    // A late failure cannot turn a changing or inaccessible directory into
    // a trustworthy absence of MCFG.
    reader=Fixture(false,t,{0x3000});
    reader.fail_address=0x3000;reader.fail_on=2;
    e=mcfg::Discover(reader,{State::Advertised,0x1000,false},scratch,sizeof scratch);
    assert(e.state==State::Incomplete && !e.count);
    reader=Fixture(false,t,{0x3000});
    e=mcfg::Discover(reader,{State::Advertised,0x1000,false},scratch,sizeof scratch);
    assert(e.state==State::Absent && !e.count && reader.reads==5);
    std::puts("PCI MCFG: bounded root, bus-zero offsets, overlaps, above-4GiB, malformed and incomplete evidence PASS");
}
}
