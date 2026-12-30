#pragma once
#include <drivers/gpu/native_iommu_firmware.hpp>

namespace kos::drivers::gpu::native_mcfg {
using namespace kos::common;
namespace acpi=kos::drivers::gpu::iommu_firmware;
using acpi::State;
using acpi::U16;
using kos::memory::boot_map::U32;
using kos::memory::boot_map::U64;
using kos::memory::boot_map::Limit;

// MCFG describes host-side enhanced PCI configuration apertures, NOT
// endpoint BAR allocation or the translation of PCI bus addresses.
constexpr unsigned MaxAllocations=64;
struct Allocation {
    uint64_t first=0, end=0; // exclusive endpoint, host physical
    uint16_t segment=0;
    uint8_t first_bus=0,last_bus=0;
};
enum class BusState : uint8_t { Unknown, NotListed, Listed, Above4G };
enum class OverlapState : uint8_t { Unknown, NoDeclaredOverlap, Overlap };
struct Evidence {
    State state=State::Missing;
    unsigned count=0;
    Allocation entries[MaxAllocations]{};
    BusState Bus(uint16_t seg,uint8_t bus) const {
        if(state!=State::Advertised) return BusState::Unknown;
        for(unsigned i=0;i<count;++i) {
            const auto& a=entries[i];
            if(a.segment!=seg || bus<a.first_bus || bus>a.last_bus) continue;
            const uint64_t first=a.first+(uint64_t(bus-a.first_bus)<<20);
            return first>=Limit || (1ull<<20)>Limit-first?BusState::Above4G:BusState::Listed;
        }
        return BusState::NotListed;
    }
    OverlapState Overlap(uint64_t first,uint64_t size) const {
        if(!size || size>~uint64_t(0)-first) return OverlapState::Unknown;
        const uint64_t end=first+size;
        // A fully checked allocation remains a conflict if another root
        // entry was inaccessible. Unknown is never claimed to be clear.
        for(unsigned i=0;i<count;++i) {
            const auto& a=entries[i];
            if(first<a.end && a.first<end) return OverlapState::Overlap;
        }
        return state==State::Advertised?OverlapState::NoDeclaredOverlap:OverlapState::Unknown;
    }
};
inline const char* BusName(BusState s) {
    switch(s) {
        case BusState::Unknown:return "unknown";
        case BusState::NotListed:return "not-listed";
        case BusState::Listed:return "listed";
        case BusState::Above4G:return "above4G";
    }
    return "unknown";
}
inline bool Decode(const uint8_t* p,uint32_t n,Evidence& out) {
    out={};out.state=State::Invalid;
    if(!p || n<60 || n>acpi::MaxTable || !acpi::Same(p,"MCFG",4) ||
       U32(p+4)!=n || p[8]!=1 || !acpi::Sum0(p,n) || U64(p+36) ||
       (n-44)%16 || (n-44)/16>MaxAllocations) return false;
    for(uint32_t at=44;at<n;at+=16) {
        const auto* v=p+at;
        const uint64_t base=U64(v);
        const uint16_t segment=U16(v+8);
        const uint8_t first_bus=v[10],last_bus=v[11];
        const uint64_t lo=uint64_t(first_bus)<<20,hi=(uint64_t(last_bus)+1)<<20;
        // Base corresponds to bus zero, not the first bus in this record.
        if(!base || (base&0xfffffull) || first_bus>last_bus || U32(v+12) ||
            base>~uint64_t(0)-hi) {out.count=0;return false;}
        const Allocation a{base+lo,base+hi,segment,first_bus,last_bus};
        for(unsigned j=0;j<out.count;++j) {
            const auto& b=out.entries[j];
            if((a.segment==b.segment && a.first_bus<=b.last_bus && b.first_bus<=a.last_bus) ||
               (a.first<b.end && b.first<a.end)) {out.count=0;return false;}
        }
        out.entries[out.count++]=a;
    }
    out.state=State::Advertised;return true;
}
// Use the same boot-only table reader as DMAR/IVRS. Never read an ECAM
// address or map PCI configuration. Root identity/size/checksum and
// every pointer are independently bounded before copying MCFG.
inline Evidence Discover(acpi::Reader& mem,acpi::Rsdp rsdp,uint8_t* scratch,uint32_t cap) {
    Evidence e{};e.state=rsdp.state;
    if(rsdp.state!=State::Advertised) return e;
    if(!scratch || cap<acpi::Header || !acpi::Span(rsdp.root,acpi::Header) ||
       !mem.Read(rsdp.root,scratch,acpi::Header)) {e.state=State::Inaccessible;return e;}
    const uint32_t len=U32(scratch+4),step=rsdp.xsdt?8:4;
    if(!acpi::Same(scratch,rsdp.xsdt?"XSDT":"RSDT",4) || len<acpi::Header || len>cap ||
        (len-acpi::Header)%step || (len-acpi::Header)/step>acpi::MaxTables ||
        !acpi::Span(rsdp.root,len)) {e.state=State::Invalid;return e;}
    if(!mem.Read(rsdp.root,scratch,len)) {e.state=State::Inaccessible;return e;}
    if(!acpi::Same(scratch,rsdp.xsdt?"XSDT":"RSDT",4) || U32(scratch+4)!=len || !acpi::Sum0(scratch,len)) {
        e.state=State::Invalid;return e;
    }
    uint64_t pointers[acpi::MaxTables]{};
    const uint32_t count=(len-acpi::Header)/step;
    for(uint32_t i=0;i<count;++i) {
        const auto* p=scratch+acpi::Header+i*step;
        pointers[i]=step==8?U64(p):U32(p);
        if(!pointers[i] || (pointers[i]>=rsdp.root && pointers[i]<rsdp.root+len))
            {e.state=State::Invalid;return e;}
        for(uint32_t j=0;j<i;++j) if(pointers[i]==pointers[j]) {e.state=State::Invalid;return e;}
    }
    bool incomplete=false,seen=false;
    for(uint32_t i=0;i<count;++i) {
        const uint64_t addr=pointers[i];
        if(!acpi::Span(addr,acpi::Header) || (addr<rsdp.root+len && rsdp.root<addr+acpi::Header) ||
           !mem.Read(addr,scratch,acpi::Header)) {incomplete=true;continue;}
        if(!acpi::Same(scratch,"MCFG",4)) continue;
        if(seen) {e.count=0;e.state=State::Invalid;return e;}
        seen=true;
        const uint32_t size=U32(scratch+4);
        if(size<60 || size>44+MaxAllocations*16 || size>cap || !acpi::Span(addr,size) ||
           (addr<rsdp.root+len && rsdp.root<addr+size)) {e.count=0;e.state=State::Invalid;return e;}
        for(uint32_t j=0;j<count;++j) if(i!=j && pointers[j]>=addr && pointers[j]<addr+size)
            {e.count=0;e.state=State::Invalid;return e;}
        if(!mem.Read(addr,scratch,size)) {incomplete=true;continue;}
        if(!Decode(scratch,size,e)) return e;
    }
    e.state=incomplete?State::Incomplete:seen?State::Advertised:State::Absent;
    return e;
}
}
