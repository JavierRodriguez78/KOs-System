#pragma once
#include <drivers/gpu/native_static_root.hpp>
#include "test_native_pci_root_resource.hpp"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
namespace static_root_tests {
using namespace kos::common;
namespace sr=kos::drivers::gpu::native_static_root;
namespace defs=kos::drivers::gpu::native_acpi_def;
namespace root=kos::drivers::gpu::native_root;
using Bytes=std::vector<uint8_t>;
inline void Append(Bytes& out,const Bytes& b){out.insert(out.end(),b.begin(),b.end());}
inline void Name(Bytes& b,const char* s){for(unsigned i=0;i<4;++i)b.push_back(uint8_t(s[i]));}
inline Bytes Package(Bytes op,const Bytes& body) {
    auto n=body.size();
    if(n+1<64)op.push_back(uint8_t(n+1));
    else {assert(n+2<4096);n+=2;op.push_back(uint8_t(0x40|(n&15)));op.push_back(uint8_t(n>>4));}
    Append(op,body);return op;
}
inline void Named(Bytes& b,const char* name,const Bytes& val) {
    b.push_back(8);Name(b,name);Append(b,val);
}
inline Bytes Device(const char* name="PCI0",uint8_t seg=0,uint8_t bus=0,
                    uint32_t mem=0x80000000,bool string=false,Bytes extra={}) {
    Bytes b;Name(b,name);
    if(string)Named(b,"_HID",{0x0d,'P','N','P','0','A','0','8',0});
    else Named(b,"_HID",{0x0c,0x41,0xd0,0x0a,0x08});
    Named(b,"_SEG",{0x0a,seg});Named(b,"_BBN",{0x0a,bus});
    auto r=root_resource_tests::Bus(bus,uint8_t(bus+15));
    root_resource_tests::Add(r,4,0,1,mem,mem+0xfff,4096);root_resource_tests::End(r,true);
    Bytes buffer{0x0a,uint8_t(r.size())};Append(buffer,r);
    Named(b,"_CRS",Package({0x11},buffer));Append(b,extra);
    return Package({0x5b,0x82},b);
}
inline Bytes Scope(const Bytes& b) {
    Bytes s{0x5c};Name(s,"_SB_");Append(s,b);return Package({0x10},s);
}
inline void Block(defs::Snapshot& s,const Bytes& aml,bool dsdt) {
    auto n=uint32_t(36+aml.size());assert(s.count<defs::MaxBlocks&&n<=defs::MaxDefinitionBytes-s.used);
    Bytes t(n);std::memcpy(t.data(),dsdt?"DSDT":"SSDT",4);
    for(unsigned i=0;i<4;++i)t[4+i]=uint8_t(n>>(8*i));
    t[8]=2;std::copy(aml.begin(),aml.end(),t.begin()+36);
    uint8_t sum=0;for(auto v:t)sum=uint8_t(sum+v);t[9]=uint8_t(0-sum);
    std::copy(t.begin(),t.end(),s.bytes+s.used);s.blocks[s.count++]={s.used,n,dsdt};
    s.used+=n;s.complete=true;
}
inline sr::Evidence Read(const Bytes& aml) {
    defs::Snapshot s{};Block(s,aml,true);return sr::Inspect(s);
}
inline void Denied(const sr::Evidence& e,sr::State st) {
    assert(e.state==st&&e.count==0);
    for(const auto& item:e.entries)assert(!item.name&&item.resource.state==root::State::Unavailable);
}
inline void Run() {
    auto valid=Scope(Device());
    auto e=Read(valid);
    assert(e.state==sr::State::Declared&&e.count==1);
    root::Span cpu{};
    assert(e.entries[0].resource.Translate({0,0},5,0x80000000,4096,false,true,0xffffffffu,cpu)==root::Match::Candidate);
    assert(cpu.first==0x80000000&&cpu.last==0x80000fff);
    e=Read(Scope(Device("PCIX",2,32,0x90000000,true)));
    assert(e.state==sr::State::Declared&&e.entries[0].resource.root.segment==2);
    defs::Snapshot s{};Block(s,valid,true);Block(s,Scope(Device("PCI1",0,16,0x90000000)),false);
    e=sr::Inspect(s);assert(e.state==sr::State::Declared&&e.count==2);
    s.complete=false;Denied(sr::Inspect(s),sr::State::Unavailable);s.complete=true;
    s.blocks[1].offset--;Denied(sr::Inspect(s),sr::State::Invalid);s.blocks[1].offset++;
    s.bytes[s.blocks[1].offset+9]^=1;Denied(sr::Inspect(s),sr::State::Invalid);s.bytes[s.blocks[1].offset+9]^=1;
    s.used++;Denied(sr::Inspect(s),sr::State::Invalid);s.used--;
    s.count=defs::MaxBlocks+1;Denied(sr::Inspect(s),sr::State::Invalid);
    s={};Block(s,valid,true);Block(s,Scope(Device("PCI1",0,0,0x90000000)),false);
    Denied(sr::Inspect(s),sr::State::Ambiguous);
    s={};Block(s,valid,true);Block(s,Scope(Device("PCI0",1,16,0x90000000)),false);
    Denied(sr::Inspect(s),sr::State::Ambiguous);
    s={};Block(s,valid,true);Block(s,Scope(Device("PCI1",1,16,0x80000000)),false);
    Denied(sr::Inspect(s),sr::State::Ambiguous);
    s={};Block(s,valid,true);Block(s,{0x14,0x06,'E','V','I','L',0},false);
    Denied(sr::Inspect(s),sr::State::Unsupported);
    Bytes x=valid;x.push_back(0xa3);Denied(Read(x),sr::State::Unsupported);
    x=valid;x[1]|=0x30;Denied(Read(x),sr::State::Invalid);
    Bytes duplicate;Named(duplicate,"_SEG",{0});
    Denied(Read(Scope(Device("PCI0",0,0,0x80000000,false,duplicate))),sr::State::Ambiguous);
    Denied(Read(Scope(Device("PCI0",0,0,0x80000000,false,{0x06,0x00,0x00}))),sr::State::Unsupported);
    Denied(Read(Scope(Device("PCI0",0,0,0x80000000,false,{0x5b,0x80}))),sr::State::Unsupported);
    Denied(Read({0x11,0x04,0x0a,0x01,0x10}),sr::State::Unsupported);
    // Unsupported root fields, mismatched buses, oversized literal lists.
    x=valid;const Bytes bbn{'_','B','B','N'};
    auto field=std::search(x.begin(),x.end(),bbn.begin(),bbn.end());
    assert(field!=x.end()&&field[4]==0x0a);field[5]=1;
    Denied(Read(x),sr::State::Unsupported);
    x=valid;const Bytes crs{'_','C','R','S'};
    field=std::search(x.begin(),x.end(),crs.begin(),crs.end());
    assert(field!=x.end()&&field[4]==0x11);field[4]=0x14;
    Denied(Read(x),sr::State::Unsupported);
    Bytes many;
    for(unsigned i=0;i<sr::MaxRoots+1;++i) {
        char name[5]={'P','C','I',char('0'+i),0};
        Append(many,Device(name,0,uint8_t(i*16),0x80000000+i*0x2000));
    }
    Denied(Read(Scope(many)),sr::State::Unsupported);
    // No scanning for apparently valid resource bytes inside opaque objects.
    x={0x11};Append(x,valid);Denied(Read(x),sr::State::Unsupported);
    for(unsigned i=0;i<valid.size();++i)assert(Read(Bytes(valid.begin(),valid.begin()+i)).count==0);
    for(unsigned i=0;i<valid.size();++i)for(uint8_t v:{uint8_t(0),uint8_t(1),uint8_t(255)}) {
        auto m=valid;m[i]=v;auto r=Read(m);assert(r.count<=sr::MaxRoots);
        if(r.state!=sr::State::Declared)assert(!r.count);
    }
    uint32_t seed=0x300ac91;
    auto rand=[&](){seed=seed*1664525u+1013904223u;return seed;};
    for(unsigned i=0;i<10000;++i) {
        Bytes m((rand()>>24)%160);for(auto& b:m)b=uint8_t(rand()>>24);
        auto r=Read(m);assert(r.state!=sr::State::Declared&&!r.count);
    }
    std::puts("static ACPI PCI roots: literal scope, device, identifiers, resource buffer, all-table denial and malformed inputs PASS (not authority)");
}
}
