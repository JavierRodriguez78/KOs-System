#pragma once
#include <drivers/gpu/native_pci.hpp>

namespace kos::drivers::gpu::native_pci {

// Conventional configuration space only (0x00..0xff). EA is a device's
// declaration of fixed allocations, NOT evidence of host address translation,
// bridge routing, exclusive platform reservation or lack of device aliases.
// Never convert this evidence into Resource{..., ..., true}.
enum class EaState : uint8_t { Absent, NoEntries, Declared, Malformed };
enum class EaBarState : uint8_t {
    NoEntry, Disabled, Writable, Unsupported, Mismatch, BadRange, Above4G, Candidate
};
struct EaBar {
    EaBarState state;
    uint64_t base, size;
};
struct EaEvidence {
    EaState state;
    uint8_t capabilities, entries;
    EaBar bars[6];
};

inline const char* EaDescription(EaState s) {
    switch(s) {
        case EaState::Absent:return "absent";
        case EaState::NoEntries:return "empty";
        case EaState::Declared:return "declared";
        case EaState::Malformed:return "malformed";
    }
    return "malformed";
}
inline const char* EaBarDescription(EaBarState s) {
    switch(s) {
        case EaBarState::NoEntry:return "none";
        case EaBarState::Disabled:return "disabled";
        case EaBarState::Writable:return "writable";
        case EaBarState::Unsupported:return "unsupported";
        case EaBarState::Mismatch:return "mismatch";
        case EaBarState::BadRange:return "bad-range";
        case EaBarState::Above4G:return "above4G";
        case EaBarState::Candidate:return "candidate";
    }
    return "bad-range";
}

// A type-0 snapshot was independently captured using Capture(). Do not use
// extended config space (the current CF8/CFC reader masks those offsets).
// Validate the WHOLE conventional capability chain before decoding EA.
// Aligned pointers, no cycles, no repeated EA, no entry crossing another
// capability header or the end of conventional configuration space.
template<class Read32>
EaEvidence DecodeEa(Read32 read,const Device& device) {
    EaEvidence out{};
    auto malformed=[](){ EaEvidence v{}; v.state=EaState::Malformed; return v; };
    if (!device.vendor || device.vendor==0xffffu || device.slot>=32u ||
        device.function>=8u) return malformed();
    const uint32_t identity=uint32_t(device.vendor)|(uint32_t(device.device)<<16);
    if(read(0)!=identity) return malformed();
    const uint32_t status=read(0x04,0x0010ffffu);
    if(status==0xffffffffu) return malformed();
    if(!(status&(1u<<20))) return out; // status capabilities-list bit
    unsigned offset=read(0x34,0xffu)&0xffu, ea=0;
    uint64_t visited=0;
    uint32_t ea_header=0;
    if(!offset) return malformed();
    while(offset) {
        if(offset<0x40 || offset>0xfcu || (offset&3u)) return malformed();
        const uint64_t bit=uint64_t(1)<<(offset/4);
        if(visited&bit) return malformed();
        visited|=bit;
        const uint32_t header=read(offset,0xffffu);
        const unsigned id=header&0xffu;
        if(header==0xffffffffu || id==0xffu) return malformed();
        ++out.capabilities;
        if(id==0x14u) {
            if(ea) return malformed();
            ea=offset; ea_header=read(offset,0x003fffffu);
        }
        offset=(header>>8)&0xffu;
    }
    if(!ea) return out;
    unsigned limit=0x100;
    for(unsigned p=ea+4;p<0x100;p+=4)
        if(visited&(uint64_t(1)<<(p/4))) {limit=p;break;}
    out.entries=uint8_t((ea_header>>16)&0x3fu);
    if(!out.entries) {out.state=EaState::NoEntries;return out;}
    offset=ea+4;
    unsigned seen_bars=0;
    for(unsigned n=0;n<out.entries;++n) {
        if(offset>=limit) return malformed();
        const uint32_t header=read(offset);
        if(header==0xffffffffu) return malformed();
        // Size includes header DWORD; the encoded field counts following
        // DWORDs. Disabled entries are skipped only within their declared size.
        const unsigned dwords=(header&7u)+1u;
        const unsigned end=offset+dwords*4u;
        if(end>limit) return malformed();
        const unsigned bei=(header>>4)&15u;
        const bool enabled=(header&0x80000000u)!=0;
        if(bei<6) {
            if(seen_bars&(1u<<bei)) return malformed();
            seen_bars|=1u<<bei;
            if(!enabled) out.bars[bei].state=EaBarState::Disabled;
        }
        if(!enabled) {offset=end;continue;}
        if(dwords<3) return malformed();
        const uint32_t lo=read(offset+4), spanlo=read(offset+8);
        if((lo&1u)||(spanlo&1u)) return malformed(); // reserved bit
        const bool base64=(lo&2u)!=0, size64=(spanlo&2u)!=0;
        if(dwords!=3u+unsigned(base64)+unsigned(size64)) return malformed();
        unsigned high=offset+12;
        uint64_t base=lo&~3u, max=(spanlo&~3u)|3u;
        if(base64) {base|=uint64_t(read(high))<<32;high+=4;}
        if(size64) {max|=uint64_t(read(high))<<32;high+=4;}
        if(high!=end || max==~uint64_t(0) || base>~uint64_t(0)-max)
            return malformed();
        if(bei<6) {
            auto& evidence=out.bars[bei];
            evidence.base=base; evidence.size=max+1;
            const auto& bar=device.bars[bei];
            const unsigned property=(header>>8)&0xffu;
            // Accept only fixed, enabled, primary non-prefetch memory BAR
            // evidence. No secondary-property guesses, reserved types,
            // prefetchable VRAM, VFs, bridge windows or expansion ROM.
            if(header&0x40000000u) evidence.state=EaBarState::Writable;
            else if(property!=0 || bar.prefetchable ||
                    (bar.kind!=BarKind::Mem32 && bar.kind!=BarKind::Mem64))
                evidence.state=EaBarState::Unsupported;
            else if(!base || !bar.base || base!=bar.base)
                evidence.state=EaBarState::Mismatch;
            else if(evidence.size<PageSize || (evidence.size&(evidence.size-1)) ||
                    (base&(evidence.size-1))) evidence.state=EaBarState::BadRange;
            else if(base+max>0xffffffffull) evidence.state=EaBarState::Above4G;
            else evidence.state=EaBarState::Candidate;
        }
        offset=end;
    }
    // Reject even apparently valid earlier entries if enabled allocations
    // of two BARs on this endpoint overlap. Still not global arbitration.
    for(unsigned i=0;i<6;++i) {
        const auto& a=out.bars[i];
        if(!a.size) continue;
        for(unsigned j=i+1;j<6;++j) {
            const auto& b=out.bars[j];
            if(b.size && a.base<=b.base+b.size-1 && b.base<=a.base+a.size-1)
                return malformed();
        }
    }
    if(read(0)!=identity) return malformed();
    out.state=EaState::Declared;
    return out;
}

// Cache only the conventional DWORDs actually consumed, then compare them
// again, including absent/empty lists. Non-EA capability payload and volatile
// PCI status bits are not evidence. Compare the BARs and endpoint identity
// against the independently captured inventory before interpreting EA.
// This is bounded boot-time consistency evidence, not an atomic snapshot,
// hotplug lifetime proof, or platform resource authority.
template<class Read32>
EaEvidence CaptureEa(Read32 read,const Device& device) {
    auto malformed=[](){ EaEvidence v{}; v.state=EaState::Malformed; return v; };
    uint32_t values[64]{}, masks[64]{};
    auto sample=[&](unsigned offset,uint32_t mask=0xffffffffu) {
        const unsigned i=offset/4;
        if(!masks[i]) values[i]=read(offset);
        masks[i]|=mask;
        return values[i];
    };
    const uint32_t id=sample(0), command=sample(4,0x0010ffffu);
    const uint32_t cls=sample(8), header=sample(0x0c,0x00ff0000u);
    const uint32_t sub=sample(0x2c);
    if(id!=(uint32_t(device.vendor)|(uint32_t(device.device)<<16)) ||
       command==0xffffffffu || cls==0xffffffffu || header==0xffffffffu ||
       sub==0xffffffffu || ((header>>16)&0x7fu)!=0 ||
       cls!=(uint32_t(device.revision)|(uint32_t(device.interface_id)<<8)|
             (uint32_t(device.subclass)<<16)|(uint32_t(device.base_class)<<24)) ||
       sub!=(uint32_t(device.subsystem_vendor)|(uint32_t(device.subsystem_device)<<16)) ||
       bool(command&2u)!=device.memory_enabled || bool(command&4u)!=device.bus_master)
        return malformed();
    uint32_t raw[6];
    for(unsigned i=0;i<6;++i) raw[i]=sample(0x10+4*i);
    Bar bars[6]{};
    DecodeBars(raw,bars);
    for(unsigned i=0;i<6;++i)
        if(bars[i].kind!=device.bars[i].kind || bars[i].base!=device.bars[i].base ||
           bars[i].prefetchable!=device.bars[i].prefetchable) return malformed();
    if(!SameRom(DecodeRom(sample(0x30)),device.rom)) return malformed();
    auto result=DecodeEa(sample,device);
    if(result.state==EaState::Malformed) return result;
    for(unsigned i=0;i<64;++i) {
        if(!masks[i]) continue;
        const uint32_t now=read(4*i);
        if(now==0xffffffffu && values[i]!=now) return malformed();
        if((now^values[i])&masks[i]) return malformed();
    }
    return result;
}

}
