#pragma once
#include <drivers/gpu/native_pci_ea.hpp>
#include <drivers/gpu/native_pci_bridge.hpp>

namespace kos::drivers::gpu::native_pci {

// Conventional segment-zero type-0 endpoints only. No BAR sizing writes,
// hotplug, VF/bridge BAR claims, ROM sizing or translation to physical addresses.
enum class EndpointState : uint8_t { Captured, OtherHeader, Unstable };
template<class Read32>
EndpointState CaptureEndpoint(Read32 read,uint8_t bus,uint8_t slot,uint8_t fn,Device& out,
                              OtherHeaderIdentity* other=nullptr) {
    out={};
    if(other)*other={};
    if(slot>=32 || fn>=8) return EndpointState::Unstable;
    const uint32_t id=read(0), header=read(0x0c);
    if(!(id&0xffffu) || (id&0xffffu)==0xffffu || header==0xffffffffu)
        return EndpointState::Unstable;
    if(((header>>16)&0x7fu)!=0u) {
        // Non-type-0 classification must itself be stable. Do not read
        // BARs or type-specific registers belonging to an unknown header.
        const uint32_t again_id=read(0), again_header=read(0x0c);
        if(again_id!=id || again_header==0xffffffffu ||
           ((again_header^header)&0x00ff0000u)) return EndpointState::Unstable;
        if(other)*other={id,bus,slot,fn,uint8_t(header>>16)};
        return EndpointState::OtherHeader;
    }
    const uint32_t cls=read(8), command=read(4), sub=read(0x2c);
    if(cls==0xffffffffu || command==0xffffffffu || sub==0xffffffffu)
        return EndpointState::Unstable;
    uint32_t raw[6];
    for(unsigned i=0;i<6;++i) raw[i]=read(0x10+4*i);
    const uint32_t rom=read(0x30);
    for(unsigned i=0;i<6;++i) if(raw[i]!=read(0x10+4*i)) return EndpointState::Unstable;
    if(read(0x30)!=rom) return EndpointState::Unstable;
    const uint32_t again_header=read(0x0c), again_command=read(4);
    if(again_header==0xffffffffu || again_command==0xffffffffu ||
       read(0)!=id || ((again_header^header)&0x00ff0000u) ||
       read(8)!=cls || ((again_command^command)&0xffffu) || read(0x2c)!=sub)
        return EndpointState::Unstable;
    Device d{};
    d.vendor=uint16_t(id); d.device=uint16_t(id>>16);
    d.subsystem_vendor=uint16_t(sub); d.subsystem_device=uint16_t(sub>>16);
    d.bus=bus; d.slot=slot; d.function=fn; d.revision=uint8_t(cls);
    d.subclass=uint8_t(cls>>16); d.interface_id=uint8_t(cls>>8);
    d.base_class=uint8_t(cls>>24);
    d.memory_enabled=(command&2u)!=0; d.bus_master=(command&4u)!=0;
    DecodeBars(raw,d.bars);
    d.rom=DecodeRom(rom);
    out=d;
    return EndpointState::Captured;
}

inline bool SameFunction(const Device& a,const Device& b) {
    return a.bus==b.bus && a.slot==b.slot && a.function==b.function;
}
// Shared by conflict and requester-peer diagnostics. An identical BDF
// or vendor/device pair alone cannot establish consistent capture identity.
inline bool SameEndpointIdentity(const Device& a,const Device& b) {
    return SameFunction(a,b)&&a.vendor==b.vendor&&a.device==b.device&&
        a.subsystem_vendor==b.subsystem_vendor&&a.subsystem_device==b.subsystem_device&&
        a.revision==b.revision&&a.base_class==b.base_class&&a.subclass==b.subclass&&
        a.interface_id==b.interface_id&&a.memory_enabled==b.memory_enabled&&
        a.bus_master==b.bus_master;
}
inline bool MemoryBase(const Bar& b) {
    return b.base && (b.kind==BarKind::Mem32 || b.kind==BarKind::Mem64);
}

// EA declarations are merely bounds evidence. A zero span means unknown,
// never that the resource is one byte (or one page) wide.
inline uint64_t DeclaredSize(const Bar& bar,const EaBar& ea) {
    if(!MemoryBase(bar) || ea.base!=bar.base ||
       (ea.state!=EaBarState::Candidate && ea.state!=EaBarState::Above4G))
        return 0;
    const uint64_t size=ea.size;
    if(size<PageSize || (size&(size-1)) || (bar.base&(size-1)) ||
       bar.base>~uint64_t(0)-(size-1)) return 0;
    return size;
}
inline bool Contains(uint64_t base,uint64_t size,uint64_t point) {
    return size && point>=base && point-base<size;
}

constexpr unsigned EndpointLimit=128;
struct ConflictEvidence {
    unsigned peer_functions=0, compared=0, same_page=0, ea_hit=0, unknown=0;
    // ROM claims remain unresolved even with a programmed base: no size
    // probing and no assumption that a disabled ROM is unassigned.
    unsigned rom_assigned=0, rom_enabled=0, rom_unknown=0, rom_hits=0;
    unsigned other_headers=0;
    bool incomplete=false;
};
inline void ObserveRom(const Rom& rom,const Device& target,const EaEvidence& ea,
                       ConflictEvidence& r) {
    if(rom.state==RomState::NoBase && !rom.base) return;
    ++r.rom_unknown;
    if((rom.state!=RomState::Disabled && rom.state!=RomState::Enabled) ||
       !rom.base || (rom.base&0x7ffu)) return;
    ++r.rom_assigned;
    if(rom.state==RomState::Enabled) ++r.rom_enabled;
    for(unsigned i=0;i<6;++i) {
        const auto& bar=target.bars[i];
        if(!MemoryBase(bar)) continue;
        // An observed ROM base on the same page or within a declared
        // target BAR is conflicting evidence, not proof of actual decode.
        if((bar.base&~uint64_t(PageSize-1))==(uint64_t(rom.base)&~uint64_t(PageSize-1)) ||
           Contains(bar.base,DeclaredSize(bar,ea.bars[i]),rom.base)) ++r.rom_hits;
    }
}
// Every programmed bridge BAR/ROM base is unresolved even when memory
// decode or ROM enable is off. Unknown headers are not silently ignored.
// A hit is an observed base sharing a page or within a declared target
// extent (not proof of actual decode). No bridge BAR span is inferred.
struct BridgeResourceEvidence {
    unsigned bar_assigned=0,rom_assigned=0,rom_enabled=0,unresolved=0,hits=0;
    bool incomplete=false;
};
inline void BridgeBaseHit(uint64_t base,const Device& target,const EaEvidence& ea,
                         BridgeResourceEvidence& r) {
    for(unsigned i=0;i<6;++i) {
        const auto& bar=target.bars[i];
        if(!MemoryBase(bar))continue;
        if((base&~uint64_t(PageSize-1))==(bar.base&~uint64_t(PageSize-1)) ||
           Contains(bar.base,DeclaredSize(bar,ea.bars[i]),base))++r.hits;
    }
}
inline BridgeResourceEvidence InspectBridgeResources(const BridgeTable& bridges,unsigned other_headers,
                                                      const Device& target,const EaEvidence& ea) {
    BridgeResourceEvidence r{};
    if(bridges.count>BridgeLimit||bridges.Topology()!=RouteState::RootUnverified) {
        r.incomplete=true;return r;
    }
    if(other_headers!=bridges.count)r.incomplete=true;
    for(unsigned i=0;i<bridges.count;++i) {
        const auto& b=bridges.entries[i].resources;
        if(!b.stable){r.incomplete=true;continue;}
        for(const auto& bar:b.bars) {
            if(bar.kind==BarKind::Invalid||bar.kind==BarKind::LegacyBelow1M) {
                ++r.unresolved;continue;
            }
            if(MemoryBase(bar)) {
                ++r.bar_assigned;++r.unresolved;BridgeBaseHit(bar.base,target,ea,r);
            }
        }
        const auto& rom=b.rom;
        if(rom.state==RomState::NoBase&&!rom.base)continue;
        ++r.unresolved;
        if((rom.state!=RomState::Disabled&&rom.state!=RomState::Enabled)||
           !rom.base||(rom.base&0x7ffu))continue;
        ++r.rom_assigned;
        if(rom.state==RomState::Enabled)++r.rom_enabled;
        BridgeBaseHit(rom.base,target,ea,r);
    }
    return r;
}
struct EndpointTable {
    struct Entry { Device device; EaEvidence ea; };
    Entry entries[EndpointLimit]{};
    unsigned count=0, other_headers=0;
    bool incomplete=false;

    void Reject(){incomplete=true;}
    void OtherHeader(){if(other_headers<65536u) ++other_headers; else incomplete=true;}
    void Add(const Device& d,const EaEvidence& ea) {
        if(count>=EndpointLimit || !d.vendor || d.vendor==0xffffu || d.slot>=32 || d.function>=8) {
            incomplete=true;return;
        }
        for(unsigned i=0;i<count;++i)
            if(SameFunction(d,entries[i].device)) {incomplete=true;return;}
        if(ea.state==EaState::Malformed) incomplete=true;
        for(const auto& bar:d.bars)
            if(bar.kind==BarKind::Invalid || bar.kind==BarKind::LegacyBelow1M) incomplete=true;
        entries[count++]={d,ea};
    }

    ConflictEvidence Inspect(const Device& target,const EaEvidence& ea) const {
        ConflictEvidence r{};
        r.incomplete=incomplete;
        r.other_headers=other_headers;
        if(count>EndpointLimit){r.incomplete=true;return r;}
        bool found=false;
        for(unsigned i=0;i<count;++i) {
            const auto& peer=entries[i];
            ObserveRom(peer.device.rom,target,ea,r);
            if(SameFunction(target,peer.device)) {
                found=true;
                if(!SameEndpointIdentity(target,peer.device) ||
                   !SameRom(target.rom,peer.device.rom)) r.incomplete=true;
                for(unsigned j=0;j<6;++j) {
                    const auto& a=target.bars[j]; const auto& b=peer.device.bars[j];
                    if(a.kind!=b.kind || a.base!=b.base || a.prefetchable!=b.prefetchable ||
                       DeclaredSize(a,ea.bars[j])!=DeclaredSize(b,peer.ea.bars[j])) r.incomplete=true;
                }
                continue;
            }
            ++r.peer_functions;
            for(unsigned a=0;a<6;++a) {
                const auto& x=target.bars[a];
                if(!MemoryBase(x)) continue;
                const auto xs=DeclaredSize(x,ea.bars[a]);
                for(unsigned b=0;b<6;++b) {
                    const auto& y=peer.device.bars[b];
                    if(!MemoryBase(y)) continue;
                    const auto ys=DeclaredSize(y,peer.ea.bars[b]);
                    ++r.compared;
                    if((x.base&~uint64_t(PageSize-1))==(y.base&~uint64_t(PageSize-1))) ++r.same_page;
                    // If both extents are known, overlapping intervals imply
                    // one contains the other's beginning. Otherwise only an
                    // observed base inside a declared extent is evidence.
                    if(Contains(x.base,xs,y.base) || Contains(y.base,ys,x.base)) ++r.ea_hit;
                    if(!xs || !ys) ++r.unknown;
                }
            }
        }
        if(!found || ea.state==EaState::Malformed) r.incomplete=true;
        return r;
    }
};
}
