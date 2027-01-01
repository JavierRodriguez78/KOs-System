#pragma once
#include <drivers/gpu/native_iommu_requester.hpp>
#include <drivers/gpu/native_iommu_amd_requester.hpp>
#include <drivers/gpu/native_dma.hpp>

namespace kos::drivers::gpu::native_dma_reservations {
namespace fw=kos::drivers::gpu::iommu_firmware;
namespace pci=kos::drivers::gpu::native_pci;
namespace dma=kos::drivers::gpu::native_dma;
using namespace kos::common;

constexpr unsigned MaxRanges=64;
enum class State:uint8_t { Unavailable, Unsupported, Incomplete, Ambiguous, Unassigned, Shared, Declared };
enum class Platform:uint8_t { None, Intel, Amd };
enum class Overlap:uint8_t { Unknown, Conflict, NoDeclaredOverlap };
struct Range { uint64_t first,last; }; // inclusive, including UINT64_MAX
struct Evidence {
    State state=State::Unavailable;
    Platform platform=Platform::None;
    uint16_t requester=0; // segment zero, not an isolation group
    uint32_t unit_offset=0; // private offset within validated snapshot, NOT register address
    unsigned records=0,count=0;
    Range ranges[MaxRanges]{};

    // Sorted union of page-aligned firmware declarations. Merge adjacent
    // ranges safely even at the last representable address.
    bool Add(uint64_t first,uint64_t last) {
        if(first>last||(first&4095u)||(last&4095u)!=4095u||count>MaxRanges)return false;
        unsigned i=0;
        while(i<count&&ranges[i].last<first&&first-ranges[i].last>1)++i;
        unsigned j=i;
        while(j<count&&(ranges[j].first<=last||ranges[j].first-last==1)) {
            if(ranges[j].first<first)first=ranges[j].first;
            if(ranges[j].last>last)last=ranges[j].last;
            ++j;
        }
        if(i==j) {
            if(count==MaxRanges)return false;
            for(unsigned k=count;k>i;--k)ranges[k]=ranges[k-1];
            ++count;
        } else {
            const unsigned removed=j-i-1;
            for(unsigned k=j;k<count;++k)ranges[k-removed]=ranges[k];
            count-=removed;
        }
        ranges[i]={first,last};++records;return true;
    }

    // Negative diagnostics only: exclude both prospective physical/bus
    // extents conservatively. Do not infer identity mapping, IVMD rights,
    // a trusted IOMMU domain, or permission to pin or map memory.
    Overlap Check(dma::PhysicalSpan physical,dma::BusSpan bus,uint64_t bus_limit) const {
        if(state!=State::Declared||count>MaxRanges||!unit_offset||
           physical.bytes!=bus.bytes||
           !dma::ValidSpan(physical.base,physical.bytes,0xffffffffull)||
           !dma::ValidSpan(bus.base,bus.bytes,bus_limit))return Overlap::Unknown;
        const uint64_t phys_end=physical.base+physical.bytes-1,bus_end=bus.base+bus.bytes-1;
        for(unsigned i=0;i<count;++i) {
            const auto& r=ranges[i];
            if(r.first>r.last)return Overlap::Unknown;
            if((physical.base<=r.last&&r.first<=phys_end)||(bus.base<=r.last&&r.first<=bus_end))
                return Overlap::Conflict;
        }
        return Overlap::NoDeclaredOverlap;
    }
};
inline Evidence Failure(State s) { Evidence e{};e.state=s;return e; }
inline uint16_t Rid(const pci::Device& d) {
    return uint16_t(uint16_t(d.bus)<<8|uint16_t(d.slot)<<3|d.function);
}
inline const char* Name(State s) {
    switch(s) {
        case State::Unavailable:return "unavailable";
        case State::Unsupported:return "unsupported";
        case State::Incomplete:return "incomplete";
        case State::Ambiguous:return "ambiguous";
        case State::Unassigned:return "unassigned";
        case State::Shared:return "shared";
        case State::Declared:return "declared";
    }
    return "incomplete";
}
inline Evidence Intel(const fw::Result& result,const fw::DmarSnapshot& snap,
                      const pci::BridgeTable& bridges,const pci::Device& d) {
    const auto r=fw::Requester(result,snap,bridges,d);
    using R=fw::RequesterState;
    if(r.state!=R::Explicit&&r.state!=R::IncludeAll) {
        return Failure(r.state==R::Unavailable?State::Unavailable:r.state==R::Unsupported?State::Unsupported:
            r.state==R::Ambiguous?State::Ambiguous:r.state==R::Unassigned?State::Unassigned:State::Incomplete);
    }
    // Requester has validated the checksum, lengths and scopes. Reject
    // unimplemented records rather than claiming the exclusion list is complete.
    const auto* p=snap.bytes;const uint32_t n=snap.length;
    fw::Result checked{};if(!fw::Dmar(p,n,checked)||checked.unsupported)return Failure(State::Unsupported);
    const auto route=bridges.Route(d.bus);
    Evidence e{};e.platform=Platform::Intel;e.requester=Rid(d);
    uint32_t all_offset=0,explicit_offset=0;
    for(uint32_t at=48;at<n;) {
        const auto* v=p+at;const uint16_t type=fw::U16(v),len=fw::U16(v+2);
        if(fw::U16(v+6)==0) {
            if(type==0) {
                if(v[4]&1u)all_offset=at;
                else if(fw::MatchScopes(v+16,len-16,bridges,route,d,false)==fw::Match::Yes)
                    explicit_offset=at;
            } else if(type==1&&fw::MatchScopes(v+24,len-24,bridges,route,d,false)==fw::Match::Yes) {
                if(!e.Add(fw::U64(v+8),fw::U64(v+16)))return Failure(State::Incomplete);
            }
        }
        at+=len;
    }
    e.unit_offset=r.state==R::Explicit?explicit_offset:all_offset;
    if(!e.unit_offset||e.records!=r.reserved)return Failure(State::Incomplete);
    e.state=State::Declared;return e;
}
inline Evidence Amd(const fw::Result& result,const fw::IvrsSnapshot& snap,
                    const pci::BridgeTable& bridges,const pci::Device& d) {
    const auto r=fw::AmdRequester(result,snap,bridges,d);
    using R=fw::AmdRequesterState;
    if(r.state==R::Alias||r.incoming_aliases)return Failure(State::Shared);
    if(r.state!=R::Explicit&&r.state!=R::All) {
        return Failure(r.state==R::Unavailable?State::Unavailable:r.state==R::Unsupported?State::Unsupported:
            r.state==R::Ambiguous?State::Ambiguous:r.state==R::Unassigned?State::Unassigned:State::Incomplete);
    }
    const auto* p=snap.bytes;const auto n=snap.length;
    Evidence e{};e.platform=Platform::Amd;e.requester=Rid(d);
    const auto route=fw::AmdFind(p,n,e.requester);
    if(route.state!=r.state||route.incoming||!route.offset)return Failure(State::Incomplete);
    e.unit_offset=route.offset;
    // AmdRequester validates all IVMD sizes/ranges/flags, including aliases.
    // Treat every applicable region as excluded, irrespective of IVMD rights.
    for(uint32_t at=48;at<n;) {
        const auto* v=p+at;const uint16_t len=fw::U16(v+2);
        if(v[0]>=0x20&&v[0]<=0x22) {
            const auto first=fw::U16(v+4),last=v[0]==0x22?fw::U16(v+6):first;
            if(v[0]==0x20||(e.requester>=first&&e.requester<=last)) {
                const uint64_t base=fw::U64(v+16),size=fw::U64(v+24);
                if(!e.Add(base,base+(size-1)))return Failure(State::Incomplete);
            }
        }
        at+=len;
    }
    if(e.records!=r.reserved)return Failure(State::Incomplete);
    e.state=State::Declared;return e;
}
inline Evidence Inspect(const fw::Result& r,const fw::DmarSnapshot& dmar,
                        const fw::IvrsSnapshot& ivrs,const pci::BridgeTable& bridges,
                        const pci::Device& device) {
    if(r.state!=fw::State::Advertised)return {};
    if(r.dmar==r.ivrs)return Failure(State::Unsupported);
    return r.dmar?Intel(r,dmar,bridges,device):Amd(r,ivrs,bridges,device);
}
}
