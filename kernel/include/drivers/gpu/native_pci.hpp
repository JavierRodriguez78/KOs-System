#pragma once
#include <common/types.hpp>

namespace kos::drivers::gpu::native_pci {
using namespace kos::common;

// PCI type-0 memory BARs are addresses, not resource extents. Never write
// all ones to a live display controller to discover its size.
enum class BarKind : uint8_t { Unassigned, Io, Mem32, Mem64, Continuation, Invalid, LegacyBelow1M };
struct Bar {
    BarKind kind;
    uint64_t base;
    bool prefetchable;
};
// Expansion ROM BAR at conventional type-0 offset 0x30. This records
// only the programmed bus base and ROM-enable bit, never size or contents.
enum class RomState : uint8_t { Unknown, NoBase, Disabled, Enabled };
struct Rom { RomState state=RomState::Unknown; uint32_t base=0; };
inline Rom DecodeRom(uint32_t raw) {
    // All ones, reserved bits and enable without a base are not evidence.
    if(raw==0xffffffffu || (raw&0x7feu)) return {};
    const uint32_t base=raw&0xfffff800u;
    if(!base) return raw==0?Rom{RomState::NoBase,0}:Rom{};
    return {(raw&1u)?RomState::Enabled:RomState::Disabled,base};
}
inline bool SameRom(const Rom& a,const Rom& b) {
    return a.state==b.state && a.base==b.base;
}
struct Device {
    uint16_t vendor, device, subsystem_vendor, subsystem_device;
    uint8_t bus, slot, function, revision, subclass, interface_id, base_class;
    bool memory_enabled, bus_master;
    Bar bars[6];
    Rom rom;
};

inline void DecodeBars(const uint32_t (&raw)[6], Bar (&out)[6]) {
    for (unsigned i=0; i<6; ++i) {
        const uint32_t lo=raw[i];
        Bar b{};
        if (!lo) b.kind=BarKind::Unassigned;
        else if (lo==0xffffffffu) b.kind=BarKind::Invalid;
        else if (lo&1u) {
            b.kind=(lo&2u)?BarKind::Invalid:BarKind::Io;
            b.base=lo&~3u;
        } else {
            b.prefetchable=(lo&8u)!=0;
            switch ((lo>>1)&3u) {
                case 0: b.kind=BarKind::Mem32; b.base=lo&~15u; break;
                case 1: b.kind=BarKind::LegacyBelow1M; b.base=lo&~15u; break;
                case 2:
                    if (i==5) { b.kind=BarKind::Invalid; break; }
                    b.kind=BarKind::Mem64;
                    b.base=(uint64_t(raw[i+1])<<32)|(lo&~15u);
                    out[i]=b;
                    out[++i]={BarKind::Continuation,0,false};
                    continue;
                default: b.kind=BarKind::Invalid; break;
            }
        }
        out[i]=b;
    }
}

// Read-only callback accepts aligned offsets. Do not interrogate bridges,
// absent functions, or non-display devices as type-0 endpoints.
template<class Read32>
bool Capture(Read32 read, uint8_t bus, uint8_t slot, uint8_t function, Device& output) {
    output={};
    if (slot>=32 || function>=8) return false;
    const uint32_t id=read(0x00);
    if (!(id&0xffffu) || (id&0xffffu)==0xffffu) return false;
    const uint32_t cls=read(0x08);
    if ((cls>>24)!=3u) return false;
    const uint32_t header=read(0x0c);
    if (((header>>16)&0x7fu)!=0u) return false;
    Device d{};
    d.vendor=uint16_t(id); d.device=uint16_t(id>>16);
    d.bus=bus; d.slot=slot; d.function=function;
    d.revision=uint8_t(cls); d.interface_id=uint8_t(cls>>8); d.subclass=uint8_t(cls>>16);
    d.base_class=uint8_t(cls>>24);
    const uint32_t subsystem=read(0x2c), command=read(0x04);
    if (subsystem==0xffffffffu || command==0xffffffffu) return false;
    d.subsystem_vendor=uint16_t(subsystem); d.subsystem_device=uint16_t(subsystem>>16);
    d.memory_enabled=(command&2u)!=0; d.bus_master=(command&4u)!=0;
    uint32_t raw[6];
    for (unsigned i=0;i<6;++i) raw[i]=read(0x10+4*i);
    DecodeBars(raw,d.bars);
    const uint32_t rom=read(0x30);
    d.rom=read(0x30)==rom?DecodeRom(rom):Rom{};
    // Match the independently captured endpoint: refuse changed BARs,
    // identity and command, but not unrelated volatile PCI status bits.
    // Unknown ROM stays diagnostic only and denies resource consistency.
    for (unsigned i=0;i<6;++i) if(raw[i]!=read(0x10+4*i)) return false;
    const uint32_t again_header=read(0x0c), again_command=read(4);
    if (again_header==0xffffffffu || again_command==0xffffffffu ||
        ((again_header^header)&0x00ff0000u) ||
        ((again_command^command)&0xffffu) || read(0)!=id ||
        read(8)!=cls || read(0x2c)!=subsystem) return false;
    output=d;
    return true;
}

inline const char* BarDescription(const Bar& b) {
    switch (b.kind) {
        case BarKind::Unassigned:return "none";
        case BarKind::Io:return b.base?"io":"io-unassigned";
        case BarKind::Mem32:return b.base?"mem32":"mem32-unassigned";
        case BarKind::Mem64:return !b.base?"mem64-unassigned":(b.base>>32)?"mem64-above4G":"mem64";
        case BarKind::Continuation:return "upper";
        case BarKind::LegacyBelow1M:return "legacy-below1M";
        case BarKind::Invalid:return "invalid";
    }
    return "invalid";
}

// A trusted platform resource authority must provide the assigned extent,
// without aliases to RAM, firmware/framebuffer or another device. No live
// caller has this authority yet on KOs i386. This is a preparatory contract.
struct Resource { uint64_t base, size; bool verified; };
struct PagePlan { uint32_t physical_page, virtual_page, pages, byte_offset, bytes; };
constexpr uint32_t PageSize=4096, MaxWindow=65536;
enum class Result : uint8_t { Ok, BadBar, NoExtent, BadExtent, OutOfRange, Above4G, BadWindow, Busy, MapFailed };

inline Result PlanWindow(const Bar& bar, const Resource& resource, uint64_t offset,
                         uint32_t bytes, uint32_t virtual_base, uint32_t capacity,
                         PagePlan& result) {
    result={};
    if ((bar.kind!=BarKind::Mem32 && bar.kind!=BarKind::Mem64) || !bar.base)
        return Result::BadBar;
    if (!resource.verified) return Result::NoExtent;
    const uint64_t extent=resource.size, base=resource.base;
    if (base!=bar.base || extent<PageSize || (extent&(extent-1)) ||
        (base&(extent-1)) || base>~uint64_t(0)-(extent-1))
        return Result::BadExtent;
    if (!bytes || offset>=extent || bytes>extent-offset) return Result::OutOfRange;
    // The current non-PAE i386 page tables cannot represent >32-bit physical
    // addresses. Reject the entire unrepresentable allocation, not only its low half.
    if (base+extent-1>0xffffffffull) return Result::Above4G;
    const uint64_t first=base+offset, page=first&~uint64_t(PageSize-1);
    const uint32_t within=uint32_t(first-page);
    const uint64_t rounded=(uint64_t(within)+bytes+PageSize-1)&~uint64_t(PageSize-1);
    if (!virtual_base || (virtual_base&(PageSize-1)) || !capacity ||
        (capacity&(PageSize-1)) || capacity>MaxWindow || rounded>capacity ||
        uint64_t(virtual_base)+capacity>0x100000000ull)
        return Result::BadWindow;
    result={uint32_t(page),virtual_base,uint32_t(rounded/PageSize),within,bytes};
    return Result::Ok;
}

// Platform adapter owns the exclusive reservation and synchronizes page
// table operations/TLBs. Reserve must reject existing mappings and forbidden
// physical aliases. Map succeeds only if it installed a supervisor-only,
// read-only, uncached (PCD/PWT) mapping; false installs nothing.
class PageMapper {
public:
    virtual bool Reserve(const PagePlan&)=0;
    virtual bool MapReadOnlyUncached(uint32_t virt,uint32_t phys)=0;
    virtual void Unmap(uint32_t virt)=0;
    virtual void Release(const PagePlan&)=0;
protected:
    ~PageMapper()=default;
};

// Rollback only mappings owned by this lease, not pre-existing pages.
class Mapping {
    PageMapper* mapper_=nullptr;
    PagePlan plan_{};
    uint32_t mapped_=0;
public:
    Mapping()=default;
    Mapping(const Mapping&)=delete;
    Mapping& operator=(const Mapping&)=delete;
    ~Mapping(){ Reset(); }
    Result Open(PageMapper& mapper,const Bar& bar,const Resource& resource,
                uint64_t offset,uint32_t bytes,uint32_t virtual_base,uint32_t capacity) {
        if(mapper_) return Result::Busy;
        PagePlan next{};
        const Result r=PlanWindow(bar,resource,offset,bytes,virtual_base,capacity,next);
        if(r!=Result::Ok) return r;
        if(!mapper.Reserve(next)) return Result::Busy;
        mapper_=&mapper; plan_=next;
        for(;mapped_<plan_.pages;++mapped_) {
            if(!mapper_->MapReadOnlyUncached(plan_.virtual_page+mapped_*PageSize,
                                             plan_.physical_page+mapped_*PageSize)) {
                Reset();
                return Result::MapFailed;
            }
        }
        return Result::Ok;
    }
    const PagePlan* Plan() const { return mapper_?&plan_:nullptr; }
    void Reset() {
        if(!mapper_) return;
        while(mapped_) mapper_->Unmap(plan_.virtual_page+--mapped_*PageSize);
        mapper_->Release(plan_);
        mapper_=nullptr; plan_={};
    }
};
}
