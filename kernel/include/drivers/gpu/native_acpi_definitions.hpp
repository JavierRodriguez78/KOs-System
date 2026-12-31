#pragma once
#include <drivers/gpu/native_iommu_firmware.hpp>

namespace kos::drivers::gpu::native_acpi_def {
using namespace kos::drivers::gpu::iommu_firmware;
constexpr unsigned MaxBlocks=16;
constexpr uint32_t MaxDefinitionBytes=2*MaxTable;
struct Block { uint32_t offset,length; bool dsdt; };
struct Snapshot {
    uint32_t used=0;
    unsigned count=0;
    bool complete=false;
    Block blocks[MaxBlocks]{};
    uint8_t bytes[MaxDefinitionBytes]{};
    void Reset() { used=0;count=0;complete=false; }
};
struct Evidence {
    State state=State::Missing;
    bool fadt=false, extended_pointer=false;
    uint32_t dsdt_bytes=0, ssdt_bytes=0;
    unsigned ssdt_count=0;
};
inline const char* DefinitionState(State s) {
    switch(s) {
        case State::Missing:return "no ACPI handoff";
        case State::Invalid:return "invalid";
        case State::Inaccessible:return "root inaccessible";
        case State::Incomplete:return "incomplete";
        case State::Absent:return "no FADT";
        case State::Advertised:return "validated envelopes";
    }
    return "unknown";
}
enum class Kind:uint8_t { Other,Fadt,Ssdt,Dsdt };
struct TableSpan { uint64_t address;uint32_t size; Kind kind; };
inline bool Overlap(uint64_t a,uint32_t an,uint64_t b,uint32_t bn) {
    // All callers prove both lengths with Span before comparing.
    return a<b+bn && b<a+an;
}

// Root and FADT/definition envelopes only. The caller's Reader must admit
// the whole span as explicitly declared firmware memory. Never follow FACS,
// GAS/register pointers, or AML references. Never evaluate AML. No physical
// pointers are retained. The complete bounded snapshot is all-or-nothing;
// on any error or missing chain, no block offsets or byte lengths are usable.
inline Evidence DiscoverDefinitions(Reader& mem,Rsdp rsdp,uint8_t* scratch,uint32_t cap,
                                    Snapshot* snap=nullptr) {
    if(snap)snap->Reset();
    Evidence e{};e.state=rsdp.state;
    auto end=[&](State s) {
        e.state=s;
        if(snap) {
            if(s==State::Advertised)snap->complete=true;
            else snap->Reset();
        }
        return e;
    };
    if(rsdp.state!=State::Advertised)return e;
    if(!scratch || cap<Header || !Span(rsdp.root,Header) ||
       !mem.Read(rsdp.root,scratch,Header)) return end(State::Inaccessible);
    const uint32_t root_len=U32(scratch+4),step=rsdp.xsdt?8:4;
    const char* root_sig=rsdp.xsdt?"XSDT":"RSDT";
    if(!Same(scratch,root_sig,4)||root_len<Header||root_len>cap||
       (root_len-Header)%step||(root_len-Header)/step>MaxTables||!Span(rsdp.root,root_len))
        return end(State::Invalid);
    if(!mem.Read(rsdp.root,scratch,root_len))return end(State::Inaccessible);
    if(!Same(scratch,root_sig,4)||U32(scratch+4)!=root_len||!Sum0(scratch,root_len))
        return end(State::Invalid);

    TableSpan tables[MaxTables]{};
    const uint32_t count=(root_len-Header)/step;
    for(uint32_t i=0;i<count;++i) {
        auto& t=tables[i];
        t.address=step==8?U64(scratch+Header+i*step):U32(scratch+Header+i*step);
        if(!t.address || (t.address>=rsdp.root&&t.address<rsdp.root+root_len))
            return end(State::Invalid);
        for(uint32_t j=0;j<i;++j)if(t.address==tables[j].address)return end(State::Invalid);
    }
    int fadt=-1;unsigned ssdt_declarations=0;
    // Inspect complete extents from bounded table headers before reading any
    // target body. Even an unrelated table with unknown extent can alias it.
    for(uint32_t i=0;i<count;++i) {
        auto& t=tables[i];
        if(!Span(t.address,Header))return end(State::Incomplete);
        if(Overlap(t.address,Header,rsdp.root,root_len))return end(State::Invalid);
        if(!mem.Read(t.address,scratch,Header))return end(State::Incomplete);
        t.size=U32(scratch+4);
        if(t.size<Header || !Span(t.address,t.size) ||
           Overlap(t.address,t.size,rsdp.root,root_len))return end(State::Invalid);
        for(uint32_t j=0;j<i;++j)
            if(Overlap(t.address,t.size,tables[j].address,tables[j].size))return end(State::Invalid);
        t.kind=Same(scratch,"FACP",4)?Kind::Fadt:Same(scratch,"SSDT",4)?Kind::Ssdt:
               Same(scratch,"DSDT",4)?Kind::Dsdt:Kind::Other;
        if(t.kind==Kind::Dsdt)return end(State::Invalid); // DSDT is referenced via FADT
        if(t.kind==Kind::Fadt) {
            if(fadt>=0)return end(State::Invalid);
            fadt=int(i);
        } else if(t.kind==Kind::Ssdt) ++ssdt_declarations;
    }
    if(fadt<0)return end(ssdt_declarations?State::Incomplete:State::Absent);
    if(ssdt_declarations>=MaxBlocks)return end(State::Incomplete);

    auto body=[&](const TableSpan& t,const char* signature) {
        if(t.size>MaxTable||t.size>cap)return State::Incomplete;
        if(!mem.Read(t.address,scratch,t.size))return State::Incomplete;
        if(!Same(scratch,signature,4)||U32(scratch+4)!=t.size||!Sum0(scratch,t.size))return State::Invalid;
        return State::Advertised;
    };
    const auto& f=tables[fadt];
    if(f.size<116)return end(State::Invalid);
    auto status=body(f,"FACP");
    if(status!=State::Advertised)return end(status);
    if(!scratch[8] || (scratch[8]>=2 && f.size<148))return end(State::Invalid);
    e.fadt=true;
    const uint64_t legacy=U32(scratch+40),extended=scratch[8]>=2?U64(scratch+140):0;
    e.extended_pointer=extended!=0;
    // Prefer a nonzero X_DSDT. If the current i386 reader cannot access it,
    // fail closed; never guess that a legacy pointer represents the same AML.
    TableSpan dsdt{extended?extended:legacy,0,Kind::Dsdt};
    if(!dsdt.address)return end(State::Invalid);
    if(!Span(dsdt.address,Header))return end(State::Incomplete);
    if(Overlap(dsdt.address,Header,rsdp.root,root_len))return end(State::Invalid);
    for(uint32_t i=0;i<count;++i)
        if(Overlap(dsdt.address,Header,tables[i].address,tables[i].size))return end(State::Invalid);
    if(!mem.Read(dsdt.address,scratch,Header))return end(State::Incomplete);
    dsdt.size=U32(scratch+4);
    if(!Same(scratch,"DSDT",4)||dsdt.size<=Header||!Span(dsdt.address,dsdt.size)||
       Overlap(dsdt.address,dsdt.size,rsdp.root,root_len))return end(State::Invalid);
    for(uint32_t i=0;i<count;++i)
        if(Overlap(dsdt.address,dsdt.size,tables[i].address,tables[i].size))return end(State::Invalid);

    uint32_t total=0;unsigned blocks=0;
    auto copy=[&](const TableSpan& t,bool is_dsdt) {
        if(t.size>MaxDefinitionBytes-total || blocks>=MaxBlocks)return State::Incomplete;
        auto s=body(t,is_dsdt?"DSDT":"SSDT");
        if(s!=State::Advertised)return s;
        if(snap) {
            snap->blocks[blocks]={total,t.size,is_dsdt};
            for(uint32_t i=0;i<t.size;++i)snap->bytes[total+i]=scratch[i];
        }
        total+=t.size;++blocks;
        if(is_dsdt)e.dsdt_bytes=t.size;
        else {++e.ssdt_count;e.ssdt_bytes+=t.size;}
        return State::Advertised;
    };
    status=copy(dsdt,true);
    if(status!=State::Advertised)return end(status);
    // Keep firmware root order, but always put the DSDT first.
    for(uint32_t i=0;i<count;++i)if(tables[i].kind==Kind::Ssdt) {
        status=copy(tables[i],false);
        if(status!=State::Advertised)return end(status);
    }
    if(snap){snap->used=total;snap->count=blocks;}
    return end(State::Advertised);
}
}
