#pragma once
#include <drivers/gpu/native_pci_root_resource.hpp>
#include <cassert>
#include <cstdio>
#include <vector>

namespace root_resource_tests {
using namespace kos::drivers::gpu::native_root;
using Bytes=std::vector<uint8_t>;
inline void Put(Bytes& b,uint64_t v,unsigned w) {
    for(unsigned i=0;i<w;++i)b.push_back(uint8_t(v>>(8*i)));
}
inline void Add(Bytes& b,unsigned w,uint8_t type,uint8_t flags,uint64_t first,
                uint64_t last,uint64_t size,uint64_t offset=0,uint8_t general=0x0c,uint64_t gran=0) {
    assert(w==2||w==4||w==8);
    b.push_back(w==2?0x88:w==4?0x87:0x8a);
    Put(b,3+5*w,2);b.push_back(type);b.push_back(general);b.push_back(flags);
    Put(b,gran,w);Put(b,first,w);Put(b,last,w);Put(b,offset,w);Put(b,size,w);
}
inline void End(Bytes& b,bool checksum=false) {
    b.push_back(0x79);b.push_back(0);
    if(checksum) {uint8_t sum=0;for(auto x:b)sum=uint8_t(sum+x);b.back()=uint8_t(0-sum);}
}
inline Bytes Bus(uint8_t start=0,uint8_t end=127) {
    Bytes b;Add(b,2,2,0,start,end,unsigned(end)-start+1);return b;
}
inline Evidence Read(Bytes b,Identity root={0,0}) {End(b);return Decode(b.data(),b.size(),root);}
inline void Denied(const Evidence& e,State state) {
    assert(e.state==state);
    Span out{1,1};
    assert(e.Translate({0,0},0,0x80000000,4096,false,true,0xffffffffull,out)!=Match::Candidate);
    assert(!out.first&&!out.last);
}
inline void Run() {
    Bytes b=Bus();
    Add(b,2,1,3,0x1000,0x1fff,0x1000);  // ordinary port I/O, not MMIO
    Add(b,4,0,1,0x80000000,0x800fffff,0x100000,0x10000000);
    Add(b,8,0,7,0x100000000ull,0x10000ffffull,0x10000,0x100000000ull);
    Add(b,4,0,0,0x82000000,0x82000fff,4096); // read-only memory
    auto full=b;End(full,true);
    const auto e=Decode(full.data(),full.size(),{0,0});
    assert(e.state==State::Declared && e.count==3 && e.has_buses && e.last_bus==127);
    Span out{};
    auto query=[&](uint64_t first,uint64_t size,bool pref=false,bool write=true,uint64_t limit=0xffffffffull) {
        return e.Translate({0,0},5,first,size,pref,write,limit,out);
    };
    assert(query(0x80000000,0x100000)==Match::Candidate && out.first==0x90000000&&out.last==0x900fffff);
    assert(query(0x800fffff,1)==Match::Candidate&&out.first==0x900fffff&&out.last==out.first);
    assert(query(0x800fffff,2)==Match::Outside&&!out.first);
    assert(query(0x7ffff000,8192)==Match::Outside&&!out.first);
    assert(query(0x90000000,1)==Match::Outside); // primary address is not a bus address
    assert(query(0x80000000,4096,true)==Match::AttributeMismatch);
    assert(query(0x82000000,4096)==Match::AttributeMismatch);
    assert(query(0x82000000,4096,false,false)==Match::Candidate);
    assert(query(0x100000000ull,0x10000,true)==Match::AboveLimit&&!out.first&&!out.last);
    assert(query(0x100000000ull,0x10000,true,true,MaxAddress)==Match::Candidate&&out.first==0x200000000ull);
    assert(query(0,1)==Match::BadRange && query(0x80000000,0)==Match::BadRange);
    assert(query(MaxAddress,2)==Match::BadRange);
    assert(e.Translate({1,0},5,0x80000000,4096,false,true,MaxAddress,out)==Match::WrongRoot);
    assert(e.Translate({0,1},5,0x80000000,4096,false,true,MaxAddress,out)==Match::WrongRoot);
    assert(e.Translate({0,0},128,0x80000000,4096,false,true,MaxAddress,out)==Match::WrongRoot);
    auto nonzero=Bus(32,63);Add(nonzero,4,0,1,0x80000000,0x8000ffff,0x10000);
    auto other=Read(nonzero,{2,32});
    assert(other.state==State::Declared);
    assert(other.Translate({2,32},63,0x80000000,4096,false,true,MaxAddress,out)==Match::Candidate);
    Denied(Read(nonzero),State::Incomplete);

    auto invalid=full;invalid.back()^=1;
    Denied(Decode(invalid.data(),invalid.size(),{0,0}),State::Invalid);
    invalid=full;invalid.push_back(0);Denied(Decode(invalid.data(),invalid.size(),{0,0}),State::Invalid);
    for(unsigned i=1;i<full.size();++i) Denied(Decode(full.data(),i,{0,0}),State::Invalid);
    Denied(Decode(nullptr,3,{0,0}),State::Invalid);
    assert(Decode(nullptr,0,{0,0}).state==State::Unavailable);

    auto x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4095);Denied(Read(x),State::Invalid);
    x=Bus();Add(x,4,0,1,0x800000ff,0x80000000,256);Denied(Read(x),State::Invalid);
    x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4096,0,0x8c);Denied(Read(x),State::Invalid);
    x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4096,0,0x0c,10);Denied(Read(x),State::Invalid);
    x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4096,0,0x0c,4095);Denied(Read(x),State::Incomplete);
    x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4096,0,0x0d);Denied(Read(x),State::Incomplete);
    x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4096,0,0x0e);Denied(Read(x),State::Incomplete);
    x=Bus();Add(x,4,1,0x13,0x1000,0x1fff,4096);Denied(Read(x),State::Incomplete); // port to memory
    x=Bus();Add(x,4,0,0x21,0x80000000,0x80000fff,4096);Denied(Read(x),State::Incomplete);
    x=Bus();Add(x,4,0,0x81,0x80000000,0x80000fff,4096);Denied(Read(x),State::Invalid);
    x=Bus();Add(x,4,0,1,0xfffff000,0xffffffff,4096,4096);Denied(Read(x),State::Incomplete);
    x=Bus();Add(x,8,0,1,MaxAddress-4095,MaxAddress,4096,4096);Denied(Read(x),State::Incomplete);
    x=Bus();Add(x,8,0,1,0x80000000,0x80000fff,4096,MaxAddress-4095);Denied(Read(x),State::Incomplete);
    x=Bus();x.push_back(0x22);x.push_back(0x01);x.push_back(0x00);Denied(Read(x),State::Incomplete);
    x=Bus();x.push_back(0x8b);Put(x,53,2);for(unsigned i=0;i<53;++i)x.push_back(0);Denied(Read(x),State::Incomplete);
    x=Bus();const auto at=x.size();Add(x,4,0,1,0x80000000,0x80000fff,4096);
    x[at+1]+=3;x.push_back(0);x.push_back('X');x.push_back(0);Denied(Read(x),State::Incomplete);
    x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4096);Add(x,2,2,0,0,127,128);Denied(Read(x),State::Ambiguous);
    x=Bus();Add(x,4,0,1,0x80000000,0x80001fff,8192);
    Add(x,4,0,1,0x80001000,0x80002fff,8192,0x100000);Denied(Read(x),State::Ambiguous);
    x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4096,0x100000);
    Add(x,4,0,7,0x80100000,0x80100fff,4096);Denied(Read(x),State::Ambiguous);
    x=Bus();Add(x,4,0,1,0x80000000,0x80000fff,4096);Add(x,4,0,1,0x80001000,0x80001fff,4096);
    auto adjacent=Read(x);assert(adjacent.state==State::Declared);
    assert(adjacent.Translate({0,0},1,0x80000000,8192,false,true,MaxAddress,out)==Match::Outside);

    // Explicit 64-bit maximum without length wrap; no truncation under i386.
    x=Bus();Add(x,8,0,1,MaxAddress-4095,MaxAddress,4096);
    auto top=Read(x);assert(top.state==State::Declared);
    assert(top.Translate({0,0},1,MaxAddress-4095,4096,false,true,MaxAddress,out)==Match::Candidate&&out.last==MaxAddress);
    x=Bus();for(unsigned i=0;i<MaxWindows+1;++i) {
        uint64_t first=0x80000000ull+i*0x2000;
        Add(x,4,0,1,first,first+4095,4096);
    }
    const auto bounded=Read(x);Denied(bounded,State::Incomplete);assert(bounded.count==MaxWindows);
    x=Bus();for(unsigned i=0;i<MaxDescriptors;++i)x.push_back(0x70);Denied(Read(x),State::Incomplete);
    x.resize(MaxTemplate+1,0);Denied(Decode(x.data(),x.size(),{0,0}),State::Invalid);

    // Mutate every byte with boundary patterns, then exercise random buffers.
    for(unsigned i=0;i<full.size();++i) for(uint8_t v:{uint8_t(0),uint8_t(1),uint8_t(0xff)}) {
        auto m=full;m[i]=v;
        auto y=Decode(m.data(),m.size(),{0,0});
        assert(y.count<=MaxWindows);
        const auto result=y.Translate({0,0},0,0x80000000,4096,false,true,MaxAddress,out);
        if(result==Match::Candidate) assert(y.state==State::Declared&&out.last>=out.first&&out.last-out.first==4095);
        else assert(!out.first&&!out.last);
    }
    uint32_t rng=0x1badc0de;
    auto random=[&](){rng=rng*1664525u+1013904223u;return rng;};
    for(unsigned i=0;i<10000;++i) {
        Bytes m((random()>>16)%256);
        for(auto& c:m)c=uint8_t(random()>>24);
        auto y=Decode(m.data(),m.size(),{0,0});assert(y.count<=MaxWindows);
        auto result=y.Translate({0,0},uint8_t(random()),uint64_t(random()),4096,false,true,0xffffffffu,out);
        if(result==Match::Candidate)assert(y.state==State::Declared&&out.last<=0xffffffffu&&out.last-out.first==4095);
        else assert(!out.first&&!out.last);
    }
    std::puts("native PCI root resources: fixed windows, translation, bounds, collisions and malformed templates PASS (not authority)");
}
}
