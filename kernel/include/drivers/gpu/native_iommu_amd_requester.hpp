#pragma once
#include <drivers/gpu/native_iommu_firmware.hpp>
#include <drivers/gpu/native_pci_bridge.hpp>

namespace kos::drivers::gpu::iommu_firmware {
// Read-only IVRS evidence for segment zero. No DTE, alias or memory
// declaration is an instruction to enable DMA or an isolation guarantee.
enum class AmdRequesterState : uint8_t { Unavailable, Unsupported, Incomplete, Ambiguous, Unassigned, Explicit, All, Alias };
struct AmdRequesterEvidence {
    AmdRequesterState state=AmdRequesterState::Unavailable;
    uint16_t reserved=0, above4g=0, incoming_aliases=0;
};
inline const char* AmdRequesterName(AmdRequesterState s) {
    switch(s) {
        case AmdRequesterState::Unavailable:return "unavailable";
        case AmdRequesterState::Unsupported:return "unsupported";
        case AmdRequesterState::Incomplete:return "incomplete";
        case AmdRequesterState::Ambiguous:return "ambiguous";
        case AmdRequesterState::Unassigned:return "unassigned";
        case AmdRequesterState::Explicit:return "explicit";
        case AmdRequesterState::All:return "all";
        case AmdRequesterState::Alias:return "alias-declared";
    }
    return "incomplete";
}
constexpr unsigned MaxDeviceEntries=1024;
struct AmdUnitMatch {
    unsigned matches=0, all=0, incoming=0;
    uint16_t alias=0;
    bool aliased=false, special=false;
};
// Decode only fixed-length entries with known semantics. Unknown entry
// types, unpaired ranges or unsupported reserved fields prevent a claim.
inline bool AmdUnit(const uint8_t* v,uint32_t n,uint32_t header,uint16_t target,AmdUnitMatch& out) {
    bool pending=false, range_alias=false;
    uint16_t first=0, to=0;
    unsigned entries=0;
    const auto record=[&](uint16_t lo,uint16_t hi,bool alias,uint16_t used) {
        if(alias && used>=lo && used<=hi) return false; // self/cyclic declaration
        if(alias && used==target) ++out.incoming;
        if(target>=lo && target<=hi) {
            ++out.matches;
            out.aliased=alias;
            out.alias=used;
        }
        return true;
    };
    for(uint32_t at=header;at<n;) {
        if(n-at<4 || ++entries>MaxDeviceEntries) return false;
        const auto* e=v+at;const uint8_t type=e[0];
        if(type>=0x80) return false; // variable/unknown types need separate support
        const uint32_t len=type<0x40?4:8;
        if(len>n-at) return false;
        const uint16_t id=U16(e+1);
        if(type==0 || type==0x40) {
            for(uint32_t j=1;j<len;++j) if(e[j]) return false;
        } else if(type==4) {
            if(!pending || id<first || e[3] || !record(first,id,range_alias,to)) return false;
            pending=false;
        } else {
            if(pending) return false;
            if(type==1) {
                if(id || ++out.all>1) return false;
            } else if(type==2 || type==0x42 || type==0x46) {
                const bool alias=type==0x42;
                if(alias && (e[4] || e[7])) return false;
                if(type==0x46 && (U32(e+4)&0x7fffffffu)) return false;
                if(!record(id,id,alias,alias?U16(e+5):0)) return false;
            } else if(type==3 || type==0x43 || type==0x47) {
                range_alias=type==0x43;
                if(range_alias && (e[4] || e[7])) return false;
                if(type==0x47 && (U32(e+4)&0x7fffffffu)) return false;
                pending=true;first=id;to=range_alias?U16(e+5):0;
            } else if(type==0x48) {
                // IOAPIC/HPET IDs may share a requester; never infer isolation.
                if(e[7]!=1 && e[7]!=2) return false;
                if(U16(e+5)==target) out.special=true;
            } else return false;
        }
        at+=len;
    }
    return !pending;
}
struct AmdRoute {
    AmdRequesterState state=AmdRequesterState::Unassigned;
    uint32_t offset=0;
    uint16_t alias=0, incoming=0;
};
inline AmdRoute AmdFind(const uint8_t* p,uint32_t n,uint16_t target) {
    AmdRoute r{}, all{};
    unsigned explicit_units=0,all_units=0,incoming=0;
    for(uint32_t at=48;at<n;) {
        const auto* v=p+at;const uint16_t len=U16(v+2);
        if(v[0]==0x10 || v[0]==0x11 || v[0]==0x40) {
            if(U16(v+16)==0) {
                // Duplicate representations (including mixed IVHD revisions)
                // require platform selection policy; do not silently prefer one.
                for(uint32_t j=48;j<at;j+=U16(p+j+2)) {
                    const auto* old=p+j;
                    if((old[0]==0x10 || old[0]==0x11 || old[0]==0x40) && U16(old+16)==0 &&
                       (U16(old+4)==U16(v+4) || U64(old+8)==U64(v+8)))
                        return {AmdRequesterState::Ambiguous};
                }
                AmdUnitMatch m{};
                if(!AmdUnit(v,len,v[0]==0x10?24:40,target,m))
                    return {AmdRequesterState::Incomplete};
                if(m.special || m.matches>1) return {AmdRequesterState::Ambiguous};
                incoming+=m.incoming;
                if(m.matches) {
                    ++explicit_units;
                    r={m.aliased?AmdRequesterState::Alias:AmdRequesterState::Explicit,at,m.alias,0};
                }
                if(m.all) {++all_units;all={AmdRequesterState::All,at,0,0};}
            }
        }
        at+=len;
    }
    if(explicit_units>1 || all_units>1 || incoming>65535) return {AmdRequesterState::Ambiguous};
    if(!explicit_units && all_units) r=all;
    r.incoming=uint16_t(incoming);
    return r;
}
inline AmdRequesterEvidence AmdRequester(const Result& result,const IvrsSnapshot& snap,
                                         const native_pci::BridgeTable& bridges,
                                         const native_pci::Device& d) {
    if(result.state!=State::Advertised) return {};
    if(!result.ivrs || result.dmar) return {AmdRequesterState::Unsupported};
    const auto* p=snap.bytes;const uint32_t n=snap.length;
    Result checked{};
    if(d.slot>=32 || d.function>=8 || n<48 || n>MaxTable ||
       !Same(p,"IVRS",4) || U32(p+4)!=n || !Sum0(p,n) || !Ivrs(p,n,checked) || checked.unsupported)
        return {AmdRequesterState::Incomplete};
    const auto route=bridges.Route(d.bus);
    if(route.state!=native_pci::RouteState::RootUnverified && route.state!=native_pci::RouteState::Routed)
        return {AmdRequesterState::Incomplete};
    const uint16_t target=uint16_t(uint16_t(d.bus)<<8 | uint16_t(d.slot)<<3 | d.function);
    const auto r=AmdFind(p,n,target);
    if(r.state==AmdRequesterState::Ambiguous || r.state==AmdRequesterState::Incomplete) return {r.state};
    if(r.state==AmdRequesterState::Alias) {
        const auto dest=AmdFind(p,n,r.alias);
        // Only a directly declared target in the same unit can be reported.
        // Chains, unknown targets, and cross-unit aliases are not resolved.
        if(dest.state!=AmdRequesterState::Explicit && dest.state!=AmdRequesterState::All)
            return {AmdRequesterState::Incomplete};
        if(dest.offset!=r.offset) return {AmdRequesterState::Ambiguous};
    }
    AmdRequesterEvidence e{r.state,0,0,r.incoming};
    for(uint32_t at=48;at<n;) {
        const auto* v=p+at;const uint16_t len=U16(v+2);
        if(v[0]>=0x20 && v[0]<=0x22) {
            const uint8_t flags=v[1];const uint16_t first=U16(v+4),last=v[0]==0x22?U16(v+6):first;
            const uint64_t base=U64(v+16),size=U64(v+24);
            if(len!=32 || !flags || (flags&0xf0u) || U64(v+8) ||
               (v[0]!=0x22 && U16(v+6)) || (v[0]==0x20 && first) ||
               last<first || !size || (base&4095u) || (size&4095u) || base>~uint64_t(0)-(size-1))
                return {AmdRequesterState::Incomplete};
            const auto match=[&](uint16_t id){return v[0]==0x20 || (id>=first && id<=last);};
            if(match(target) || (r.state==AmdRequesterState::Alias && match(r.alias))) {
                ++e.reserved;
                if(base+size-1>=Limit) ++e.above4g;
            }
        }
        at+=len;
    }
    return e;
}
}
