#pragma once
#include <drivers/gpu/native_acpi_definitions.hpp>
#include <drivers/gpu/native_pci_root_resource.hpp>

// Deliberately tiny, non-executing AML literal profile. This is diagnostic
// evidence only: never scan for byte signatures, skip unknown terms, evaluate
// AML, infer defaults or treat a resource declaration as allocation authority.
namespace kos::drivers::gpu::native_static_root {
namespace defs=kos::drivers::gpu::native_acpi_def;
namespace acpi=kos::drivers::gpu::iommu_firmware;
namespace root=kos::drivers::gpu::native_root;
using namespace kos::common;
constexpr unsigned MaxRoots=8;
enum class State:uint8_t { Unavailable, Invalid, Unsupported, Ambiguous, Declared };
struct Entry { uint32_t name=0; root::Evidence resource{}; };
struct Evidence {
    State state=State::Unavailable;
    unsigned count=0;
    Entry entries[MaxRoots]{};
};
struct Cursor {
    const uint8_t* p;
    uint32_t left;
    bool Byte(uint8_t& v) {
        if(!left)return false;
        v=*p++;--left;return true;
    }
    bool Take(uint32_t n,const uint8_t*& v) {
        if(n>left)return false;
        v=p;p+=n;left-=n;return true;
    }
    // PkgLength includes its own encoded bytes, not the opcode.
    bool Package(Cursor& child) {
        uint8_t lead;
        if(!Byte(lead))return false;
        unsigned follow=lead>>6;
        if(follow&&(lead&0x30))return false;
        uint32_t len=follow?lead&15:lead&63;
        for(unsigned i=0;i<follow;++i) {
            uint8_t x;if(!Byte(x))return false;
            len|=uint32_t(x)<<(4+8*i);
        }
        if(len<follow+1)return false;
        len-=follow+1;
        const uint8_t* b;
        if(!Take(len,b))return false;
        child={b,len};return true;
    }
};
constexpr uint32_t Name(char a,char b,char c,char d) {
    return uint32_t(uint8_t(a))|(uint32_t(uint8_t(b))<<8)|
           (uint32_t(uint8_t(c))<<16)|(uint32_t(uint8_t(d))<<24);
}
inline State NameSeg(Cursor& c,uint32_t& name) {
    if(!c.left)return State::Invalid;
    // These are legal AML NameString forms outside the literal profile.
    if(*c.p==0||*c.p==0x2e||*c.p==0x2f||*c.p==0x5c||*c.p==0x5e)return State::Unsupported;
    const uint8_t* b;if(!c.Take(4,b))return State::Invalid;
    for(unsigned i=0;i<4;++i)
        if(!(b[i]=='_'||(b[i]>='A'&&b[i]<='Z')||(i&&b[i]>='0'&&b[i]<='9')))return State::Invalid;
    name=uint32_t(root::Value(b,4));return State::Declared;
}
inline State Integer(Cursor& c,uint8_t op,uint64_t& value) {
    if(op==0||op==1){value=op;return State::Declared;}
    const unsigned n=op==0x0a?1:op==0x0b?2:op==0x0c?4:op==0x0e?8:0;
    if(!n)return State::Unsupported;
    const uint8_t* b;if(!c.Take(n,b))return State::Invalid;
    value=root::Value(b,n);return State::Declared;
}
inline State Device(Cursor c,Evidence& e) {
    uint32_t name;
    auto ns=NameSeg(c,name);if(ns!=State::Declared)return ns;
    // Do not accept reserved namespace names for device declarations.
    if((name&255)=='_')return State::Unsupported;
    unsigned seen=0;bool pci=false;
    uint64_t seg=0,bus=0,buflen=0;
    const uint8_t* buffer=nullptr;
    while(c.left) {
        uint8_t op;
        if(!c.Byte(op)||op!=0x08)return State::Unsupported; // NameOp only
        uint32_t field;ns=NameSeg(c,field);if(ns!=State::Declared)return ns;
        if(!c.Byte(op))return State::Invalid;
        unsigned bit=field==Name('_','H','I','D')?1:field==Name('_','S','E','G')?2:
                     field==Name('_','B','B','N')?4:field==Name('_','C','R','S')?8:0;
        if(!bit)return State::Unsupported;
        if(seen&bit)return State::Ambiguous;
        seen|=bit;
        if(bit==1) {
            if(op==0x0d) {
                const uint8_t* s;if(!c.Take(8,s))return State::Invalid;
                pci=(acpi::Same(s,"PNP0A03",7)||acpi::Same(s,"PNP0A08",7))&&!s[7];
                if(!pci)return State::Unsupported;
            } else {
                uint64_t v=0;
                auto st=Integer(c,op,v);if(st!=State::Declared)return st;
                pci=op==0x0c&&(v==0x030ad041||v==0x080ad041);
                if(!pci)return State::Unsupported;
            }
        } else if(bit==8) {
            if(op!=0x11)return State::Unsupported;
            Cursor b{};if(!c.Package(b)||!b.Byte(op))return State::Invalid;
            auto st=Integer(b,op,buflen);if(st!=State::Declared)return st;
            // Do not emulate implicit zero-fill or ignore trailing bytes.
            if(buflen!=b.left||buflen>root::MaxTemplate||!buflen)return State::Unsupported;
            if(!b.Take(uint32_t(buflen),buffer))return State::Invalid;
        } else {
            auto st=Integer(c,op,bit==2?seg:bus);if(st!=State::Declared)return st;
        }
    }
    if(seen!=15||!pci||seg>65535||bus>255)return State::Unsupported;
    if(e.count==MaxRoots)return State::Unsupported;
    auto decoded=root::Decode(buffer,uint32_t(buflen),{uint16_t(seg),uint8_t(bus)});
    if(decoded.state!=root::State::Declared)
        return decoded.state==root::State::Invalid?State::Invalid:
               decoded.state==root::State::Ambiguous?State::Ambiguous:State::Unsupported;
    for(unsigned i=0;i<e.count;++i) {
        const auto& prior=e.entries[i];
        if(prior.name==name)return State::Ambiguous;
        if(prior.resource.root.segment==seg &&
           prior.resource.first_bus<=decoded.last_bus &&
           decoded.first_bus<=prior.resource.last_bus)return State::Ambiguous;
        for(unsigned j=0;j<prior.resource.count;++j)
            for(unsigned k=0;k<decoded.count;++k)
                if(root::Overlaps(prior.resource.windows[j].cpu,decoded.windows[k].cpu))
                    return State::Ambiguous;
    }
    e.entries[e.count++]={name,decoded};
    return State::Declared;
}
inline State Block(Cursor c,Evidence& e) {
    // All blocks must consist exclusively of explicit Scope(\\_SB_) sections
    // containing direct Device declarations. No methods, aliases, parent
    // references, external names, conditionals, operation regions or skips.
    while(c.left) {
        uint8_t op;
        if(!c.Byte(op)||op!=0x10)return State::Unsupported;
        Cursor scope{};
        if(!c.Package(scope))return State::Invalid;
        if(!scope.Byte(op)||op!=0x5c)return State::Unsupported;
        uint32_t name;
        auto ns=NameSeg(scope,name);if(ns!=State::Declared)return ns;
        if(name!=Name('_','S','B','_'))return State::Unsupported;
        while(scope.left) {
            if(!scope.Byte(op)||op!=0x5b)return State::Unsupported;
            if(!scope.Byte(op))return State::Invalid;
            if(op!=0x82)return State::Unsupported;
            Cursor device{};if(!scope.Package(device))return State::Invalid;
            auto st=Device(device,e);if(st!=State::Declared)return st;
        }
    }
    return State::Declared;
}
inline void Reset(Evidence& e,State s=State::Unavailable) {
    e.state=s;e.count=0;
    for(auto& entry:e.entries)entry=Entry{};
}
inline const char* Name(State s) {
    switch(s) {
        case State::Unavailable:return "unavailable";
        case State::Invalid:return "invalid";
        case State::Unsupported:return "unsupported";
        case State::Ambiguous:return "ambiguous";
        case State::Declared:return "declared";
    }
    return "invalid";
}
// Caller supplies storage rather than putting an eight-root table on a
// kernel stack. Clear all entries on entry and every failed parse.
inline void InspectInto(const defs::Snapshot& snapshot,Evidence& result) {
    Reset(result);
    if(!snapshot.complete)return;
    if(!snapshot.count||snapshot.count>defs::MaxBlocks||snapshot.used>defs::MaxDefinitionBytes) {
        Reset(result,State::Invalid);return;
    }
    uint32_t pos=0;
    for(unsigned i=0;i<snapshot.count;++i) {
        const auto& b=snapshot.blocks[i];
        if(b.offset!=pos||b.length<acpi::Header||b.length>acpi::MaxTable||
           b.length>snapshot.used-pos||b.dsdt!=(i==0)) {Reset(result,State::Invalid);return;}
        const uint8_t* data=snapshot.bytes+pos;
        if(!acpi::Same(data,i?"SSDT":"DSDT",4)||acpi::U32(data+4)!=b.length||
           !acpi::Sum0(data,b.length)) {Reset(result,State::Invalid);return;}
        auto st=Block({data+acpi::Header,b.length-acpi::Header},result);
        if(st!=State::Declared) {Reset(result,st);return;}
        pos+=b.length;
    }
    if(pos!=snapshot.used){Reset(result,State::Invalid);return;}
    if(!result.count){Reset(result,State::Unsupported);return;}
    result.state=State::Declared;
}
// Host convenience; runtime uses caller-owned storage above.
inline Evidence Inspect(const defs::Snapshot& snapshot) {
    Evidence result{};InspectInto(snapshot,result);return result;
}
}
