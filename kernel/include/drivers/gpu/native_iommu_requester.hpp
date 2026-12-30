#pragma once
#include <drivers/gpu/native_iommu_firmware.hpp>
#include <drivers/gpu/native_pci_bridge.hpp>

namespace kos::drivers::gpu::iommu_firmware {
// PCI segment zero only: the existing legacy configuration inventory cannot
// identify other segments, non-PCI requester aliases or ACS isolation groups.
// A route is firmware evidence, never authority to create a DMA domain.
enum class RequesterState : uint8_t { Unavailable, Unsupported, Incomplete, Ambiguous, Unassigned, Explicit, IncludeAll };
struct RequesterEvidence {
    RequesterState state=RequesterState::Unavailable;
    uint16_t reserved=0, above4g=0;
};
inline const char* RequesterName(RequesterState s) {
    switch(s) {
        case RequesterState::Unavailable:return "unavailable";
        case RequesterState::Unsupported:return "unsupported";
        case RequesterState::Incomplete:return "incomplete";
        case RequesterState::Ambiguous:return "ambiguous";
        case RequesterState::Unassigned:return "unassigned";
        case RequesterState::Explicit:return "explicit";
        case RequesterState::IncludeAll:return "include-all";
    }
    return "incomplete";
}
enum class Match : uint8_t { No, Yes, Unknown };
inline Match MatchScope(const uint8_t* s, uint32_t len,
                        const native_pci::BridgeTable& bridges,
                        const native_pci::BridgeRoute& route,
                        const native_pci::Device& d) {
    // All lengths/path pairs are validated by Dmar before this helper.
    if(s[0]<1 || s[0]>4 || s[2] || s[3]) return Match::Unknown;
    uint8_t bus=s[5];
    // No implicit root on a nonzero bus.
    const auto start=bridges.Trace(bus);
    if(start.state!=native_pci::RouteState::RootUnverified &&
       start.state!=native_pci::RouteState::Routed) return Match::Unknown;
    for(uint32_t i=6;i<len;i+=2) {
        const uint8_t slot=s[i], fn=s[i+1];
        const bool last=i+2==len;
        if(last && s[0]!=2) {
            if(bus!=d.bus || slot!=d.slot || fn!=d.function) return Match::No;
            return s[0]==1?Match::Yes:Match::Unknown; // special requester alias
        }
        int found=-1;
        for(unsigned j=0;j<bridges.count;++j) {
            const auto& b=bridges.entries[j];
            if(b.bus!=bus || b.slot!=slot || b.function!=fn) continue;
            if(found>=0) return Match::Unknown;
            found=int(j);
        }
        if(found<0) return Match::Unknown;
        if(last) {
            for(unsigned j=0;j<route.depth;++j)
                if(route.indices[j]==unsigned(found)) return Match::Yes;
            return Match::No;
        }
        bus=bridges.entries[found].secondary;
    }
    return Match::Unknown;
}
inline Match MatchScopes(const uint8_t* p,uint32_t n,
                         const native_pci::BridgeTable& bridges,
                         const native_pci::BridgeRoute& route,
                         const native_pci::Device& d,bool include_all) {
    bool found=false, unknown=false;
    for(uint32_t at=0;at<n;) {
        const uint32_t len=p[at+1];
        if(include_all && (p[at]==1 || p[at]==2)) return Match::Unknown;
        const auto m=MatchScope(p+at,len,bridges,route,d);
        found|=m==Match::Yes; unknown|=m==Match::Unknown;
        at+=len;
    }
    return unknown?Match::Unknown:found?Match::Yes:Match::No;
}
inline RequesterEvidence Requester(const Result& result,const DmarSnapshot& snap,
                                    const native_pci::BridgeTable& bridges,
                                    const native_pci::Device& d) {
    if(result.state!=State::Advertised) return {};
    if(!result.dmar || result.ivrs) return {RequesterState::Unsupported};
    const uint32_t n=snap.length;
    const auto* p=snap.bytes;
    Result checked{};
    if(d.slot>=32 || d.function>=8 || n<48 || n>MaxTable ||
       !Same(p,"DMAR",4) || U32(p+4)!=n || !Sum0(p,n) || !Dmar(p,n,checked))
        return {RequesterState::Incomplete};
    const auto route=bridges.Route(d.bus);
    if(route.state!=native_pci::RouteState::RootUnverified &&
       route.state!=native_pci::RouteState::Routed) return {RequesterState::Incomplete};
    unsigned explicit_units=0, all_units=0;
    RequesterEvidence e{};
    for(uint32_t at=48;at<n;) {
        const uint16_t type=U16(p+at),len=U16(p+at+2);
        const auto* v=p+at;
        // DRHD and RMRR both carry segment at offset 6.
        if((type==0 || type==1) && U16(v+6)==0) {
            if(type==0) {
                if((v[4]&~1u)||v[5]) return {RequesterState::Incomplete};
                // Two descriptions of the same unit are contradictory.
                for(uint32_t j=48;j<at;j+=U16(p+j+2))
                    if(U16(p+j)==0 && U16(p+j+6)==0 && U64(p+j+8)==U64(v+8))
                        return {RequesterState::Ambiguous};
                const bool all=v[4]&1u;
                const auto m=MatchScopes(v+16,len-16,bridges,route,d,all);
                if(m==Match::Unknown) return {RequesterState::Incomplete};
                if(all) ++all_units;
                else if(m==Match::Yes) ++explicit_units;
            } else {
                if(v[4] || v[5]) return {RequesterState::Incomplete};
                const uint64_t base=U64(v+8), last=U64(v+16);
                if((base&4095u) || (last&4095u)!=4095u) return {RequesterState::Incomplete};
                const auto m=MatchScopes(v+24,len-24,bridges,route,d,false);
                if(m==Match::Unknown) return {RequesterState::Incomplete};
                if(m==Match::Yes) {++e.reserved;if(last>=Limit) ++e.above4g;}
            }
        }
        at+=len;
    }
    if(explicit_units>1 || all_units>1) return {RequesterState::Ambiguous};
    e.state=explicit_units?RequesterState::Explicit:all_units?RequesterState::IncludeAll:RequesterState::Unassigned;
    return e;
}
}
