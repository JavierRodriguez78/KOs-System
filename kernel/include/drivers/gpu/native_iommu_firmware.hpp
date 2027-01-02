#pragma once
#include <common/types.hpp>
#include <memory/boot_memory_map.hpp>

// Read-only, bounded ACPI discovery. This reports firmware declarations,
// not a verified remapping unit, requester identity, isolation or DMA permit.
namespace kos::drivers::gpu::iommu_firmware {
using namespace kos::common;
using namespace kos::memory::boot_map;
constexpr uint32_t Header = 36, MaxTables = 128, MaxTable = 65536, MaxRecords = 256;
enum class State : uint8_t { Missing, Invalid, Inaccessible, Incomplete, Absent, Advertised };
struct Result {
    State state = State::Missing;
    uint16_t tables = 0, intel_units = 0, intel_reserved = 0;
    uint16_t amd_units = 0, amd_reserved = 0, unsupported = 0;
    bool dmar = false, ivrs = false, xsdt = false;
};
struct DmarSnapshot { uint32_t length=0; uint8_t bytes[MaxTable]{}; };
struct IvrsSnapshot { uint32_t length=0; uint8_t bytes[MaxTable]{}; };
struct Reader {
    virtual bool Read(uint64_t address, uint8_t* out, uint32_t length) = 0;
    virtual ~Reader() = default;
};
inline uint16_t U16(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(p[1]) << 8; }
inline bool Same(const uint8_t* p, const char* s, uint32_t n) {
    for (uint32_t i=0;i<n;++i) if (p[i]!=uint8_t(s[i])) return false;
    return true;
}
inline bool Sum0(const uint8_t* p, uint32_t n) {
    uint8_t sum=0; for (uint32_t i=0;i<n;++i) sum=uint8_t(sum+p[i]); return !sum;
}
inline bool Span(uint64_t address, uint32_t n) { return address && n && address<Limit && n<=Limit-address; }
inline const char* Name(State s) {
    switch(s) {
        case State::Missing: return "no ACPI handoff";
        case State::Invalid: return "invalid ACPI evidence";
        case State::Inaccessible: return "ACPI root inaccessible";
        case State::Incomplete: return "incomplete ACPI evidence";
        case State::Absent: return "no remapping table advertised";
        case State::Advertised: return "firmware advertised";
    }
    return "unknown";
}
// Multiboot2 ACPI tags 14 (RSDP v1) / 15 (RSDP v2+). Prefer a
// valid new tag; never silently fall back if it is malformed. The caller
// supplies the already bounded boot information byte span.
struct Rsdp { State state=State::Missing; uint64_t root=0; bool xsdt=false; };
inline Rsdp ParseRsdp(const uint8_t* p,uint32_t n,bool extended) {
    if (!p || n<20 || !Same(p,"RSD PTR ",8) || !Sum0(p,20)) return {State::Invalid};
    if (extended) {
        if (n<36 || p[15]<2 || U32(p+20)<36 || U32(p+20)>n || !Sum0(p,U32(p+20))) return {State::Invalid};
        const uint64_t x=U64(p+24);
        if (x) return {State::Advertised,x,true};
    } else if (p[15]!=0) return {State::Invalid};
    const uint64_t r=U32(p+16);
    return r?Rsdp{State::Advertised,r,false}:Rsdp{State::Invalid};
}
inline Rsdp Handoff(const uint8_t* p,uint32_t n) {
    if (!p) return {};
    if (n<16 || n>MaxBytes || (n&7u) || U32(p)!=n || U32(p+4)!=0) return {State::Invalid};
    Rsdp old{}, newer{}; bool seen_old=false,seen_new=false;
    for (uint32_t at=8; at<n;) {
        if (n-at<8) return {State::Invalid};
        const uint32_t type=U32(p+at),size=U32(p+at+4);
        if (size<8 || size>n-at) return {State::Invalid};
        const uint32_t stride=(size+7u)&~7u;
        if (stride>n-at) return {State::Invalid};
        if (!type) {
            if (size!=8 || at+8!=n) return {State::Invalid};
            if ((seen_old&&old.state==State::Invalid)||(seen_new&&newer.state==State::Invalid)) return {State::Invalid};
            return seen_new?newer:old;
        }
        if (type==14 || type==15) {
            bool& seen=type==14?seen_old:seen_new;
            if (seen) return {State::Invalid};
            seen=true;
            (type==14?old:newer)=ParseRsdp(p+at+8,size-8,type==15);
        }
        at+=stride;
    }
    return {State::Invalid};
}
inline bool Scopes(const uint8_t* p,uint32_t n) {
    for (uint32_t at=0;at<n;) {
        if (n-at<6) return false;
        const uint32_t len=p[at+1];
        if (len<8 || len>n-at || ((len-6)&1u)) return false;
        for(uint32_t i=6;i<len;i+=2) if(p[at+i]>31 || p[at+i+1]>7) return false;
        at+=len;
    }
    return true;
}
inline bool Dmar(const uint8_t* p,uint32_t n,Result& r) {
    if(n<48 || p[8]!=1 || p[36]>63) return false;
    uint32_t records=0;
    for(uint32_t at=48;at<n;) {
        if(n-at<4 || ++records>MaxRecords) return false;
        const uint16_t type=U16(p+at),len=U16(p+at+2);
        if(len<4 || len>n-at) return false;
        const auto* v=p+at;
        if(type==0) {
            if(len<16 || !U64(v+8) || (U64(v+8)&4095u) || !Scopes(v+16,len-16)) return false;
            if(!(v[4]&1u) && len==16) return false;
            ++r.intel_units;
        } else if(type==1) {
            if(len<32 || U64(v+16)<U64(v+8) || !Scopes(v+24,len-24)) return false;
            ++r.intel_reserved;
        } else ++r.unsupported; // no interpretation of unimplemented types/semantics
        at+=len;
    }
    return r.intel_units!=0;
}
inline bool Ivrs(const uint8_t* p,uint32_t n,Result& r) {
    if(n<48) return false;
    uint32_t records=0;
    for(uint32_t at=48;at<n;) {
        if(n-at<4 || ++records>MaxRecords) return false;
        const uint8_t type=p[at]; const uint16_t len=U16(p+at+2);
        if(len<4 || len>n-at) return false;
        // Count only defined hardware and reserved-memory block envelopes.
        // Device entry/alias interpretation deliberately deferred.
        if(type==0x10 || type==0x11 || type==0x40) {
            if(len<(type==0x10?24:40) || !U64(p+at+8) || (U64(p+at+8)&4095u)) return false;
            ++r.amd_units;
        } else if(type==0x20 || type==0x21 || type==0x22) {
            if(len<32) return false;
            ++r.amd_reserved;
        } else ++r.unsupported;
        at+=len;
    }
    return r.amd_units!=0;
}
// Validate the full root-table directory before copying either target.
// Read only headers for unrelated tables, but validate their declared
// extents as well: another table must not alias a target or the root.
// Snapshots are all-or-nothing on invalid/incomplete evidence. Never
// follow addresses inside a remapping table or read any remapping MMIO.
inline Result Discover(Reader& mem,Rsdp rsdp,uint8_t* scratch,uint32_t cap,DmarSnapshot* dmar=nullptr,IvrsSnapshot* ivrs=nullptr) {
    if(dmar) dmar->length=0;
    if(ivrs) ivrs->length=0;
    Result r{}; r.state=rsdp.state; r.xsdt=rsdp.xsdt;
    auto finish=[&](State state) {
        r.state=state;
        if(state!=State::Advertised) {
            if(dmar)dmar->length=0;
            if(ivrs)ivrs->length=0;
        }
        return r;
    };
    if(rsdp.state!=State::Advertised) return r;
    if(!scratch || cap<Header || !Span(rsdp.root,Header) ||
       !mem.Read(rsdp.root,scratch,Header)) return finish(State::Inaccessible);
    uint8_t root_header[Header]{};
    for(uint32_t i=0;i<Header;++i)root_header[i]=scratch[i];
    const auto same_root_header=[&]() {
        for(uint32_t i=0;i<Header;++i)if(scratch[i]!=root_header[i])return false;
        return true;
    };
    const uint32_t len=U32(scratch+4),step=rsdp.xsdt?8:4;
    if(!Same(scratch,rsdp.xsdt?"XSDT":"RSDT",4) || len<Header || len>cap ||
        (len-Header)%step || (len-Header)/step>MaxTables || !Span(rsdp.root,len))
        return finish(State::Invalid);
    if(!mem.Read(rsdp.root,scratch,len)) return finish(State::Inaccessible);
    if(!same_root_header() || !Sum0(scratch,len))return finish(State::Invalid);
    enum class Kind:uint8_t { Other,Intel,Amd };
    // Keep only the relevant child header fields, not another table-sized
    // stack buffer. Header checks do not read unrelated payloads.
    struct Table { uint64_t address;uint32_t size,signature;uint16_t revision_checksum;Kind kind; };
    const auto same_header=[&](const Table& t) {
        return U32(scratch)==t.signature && U32(scratch+4)==t.size &&
               U16(scratch+8)==t.revision_checksum;
    };
    Table tables[MaxTables]{};
    const uint32_t count=(len-Header)/step;
    const auto overlap=[](uint64_t a,uint32_t an,uint64_t b,uint32_t bn) {
        // Both spans have passed Span(), so exclusive endpoints cannot wrap.
        return a<b+bn && b<a+an;
    };
    for(uint32_t i=0;i<count;++i) {
        auto& t=tables[i];
        t.address=step==8?U64(scratch+Header+i*step):U32(scratch+Header+i*step);
        if(!t.address || (t.address>=rsdp.root && t.address<rsdp.root+len))
            return finish(State::Invalid);
        for(uint32_t j=0;j<i;++j)
            if(tables[j].address==t.address)return finish(State::Invalid);
    }
    bool intel_seen=false,amd_seen=false;
    for(uint32_t i=0;i<count;++i) {
        auto& t=tables[i];
        if(!Span(t.address,Header))return finish(State::Incomplete);
        if(overlap(t.address,Header,rsdp.root,len))return finish(State::Invalid);
        // Reject a header inside an already declared extent before reading.
        for(uint32_t j=0;j<i;++j)
            if(overlap(t.address,Header,tables[j].address,tables[j].size))
                return finish(State::Invalid);
        if(!mem.Read(t.address,scratch,Header))return finish(State::Incomplete);
        ++r.tables;
        t.size=U32(scratch+4);t.signature=U32(scratch);
        t.revision_checksum=U16(scratch+8);
        if(t.size<Header || !Span(t.address,t.size) ||
           overlap(t.address,t.size,rsdp.root,len))return finish(State::Invalid);
        for(uint32_t j=0;j<i;++j)
            if(overlap(t.address,t.size,tables[j].address,tables[j].size))
                return finish(State::Invalid);
        t.kind=Same(scratch,"DMAR",4)?Kind::Intel:Same(scratch,"IVRS",4)?Kind::Amd:Kind::Other;
        if(t.kind!=Kind::Other) {
            bool& seen=t.kind==Kind::Intel?intel_seen:amd_seen;
            if(seen || t.size<48 || t.size>MaxTable || t.size>cap)
                return finish(State::Invalid);
            seen=true;
        }
    }
    for(uint32_t i=0;i<count;++i) {
        const auto& t=tables[i];
        if(t.kind==Kind::Other)continue;
        const bool intel=t.kind==Kind::Intel;
        if(!mem.Read(t.address,scratch,t.size))return finish(State::Incomplete);
        if(!same_header(t) || !Sum0(scratch,t.size) || !(intel?Dmar(scratch,t.size,r):Ivrs(scratch,t.size,r)))
            return finish(State::Invalid);
        (intel?r.dmar:r.ivrs)=true;
        if(intel && dmar) {
            for(uint32_t j=0;j<t.size;++j)dmar->bytes[j]=scratch[j];
            dmar->length=t.size;
        }
        if(!intel && ivrs) {
            for(uint32_t j=0;j<t.size;++j)ivrs->bytes[j]=scratch[j];
            ivrs->length=t.size;
        }
    }
    // No target or absence is reported until the directory and all child
    // signatures/extents/revision/checksum bytes still match. This catches
    // a valid-checksum pointer reorder and changes even to unrelated headers.
    // It is sampled consistency evidence, not an atomic firmware snapshot:
    // no unrelated body or remapping MMIO read, no target body reread.
    for(uint32_t i=0;i<count;++i) {
        const auto& t=tables[i];
        if(!mem.Read(t.address,scratch,Header))return finish(State::Incomplete);
        if(!same_header(t))return finish(State::Invalid);
    }
    if(!mem.Read(rsdp.root,scratch,len))return finish(State::Incomplete);
    if(!same_root_header()||!Sum0(scratch,len))return finish(State::Invalid);
    for(uint32_t i=0;i<count;++i) {
        const uint64_t address=step==8?U64(scratch+Header+i*step):U32(scratch+Header+i*step);
        if(address!=tables[i].address)return finish(State::Invalid);
    }
    return finish(r.dmar||r.ivrs?State::Advertised:State::Absent);
}

}
