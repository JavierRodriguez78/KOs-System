#include <drivers/gpu/native_acpi_definitions.hpp>
#include <drivers/gpu/native_iommu_firmware.hpp>
#include <drivers/gpu/native_iommu_requester.hpp>
#include "test_native_iommu_amd_requester.hpp"
#include <cstdlib>
#include "test_native_pci_mcfg.hpp"
#include "test_native_static_root.hpp"
#include "test_native_root_cross.hpp"
#include "test_native_dma_reservations.hpp"
#include "test_native_dma_peer_units.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include <fstream>
#include <algorithm>
#include <initializer_list>
#include <functional>
namespace iommu = kos::drivers::gpu::iommu_firmware;
using namespace iommu;
namespace {
void put(std::vector<uint8_t>& v,size_t at,uint64_t value,size_t n) {
    for(size_t i=0;i<n;++i) v.at(at+i)=uint8_t(value>>(i*8));
}
void fix(std::vector<uint8_t>& v,size_t at,size_t len) {
    v.at(at)=0;uint8_t sum=0;for(size_t i=0;i<len;++i)sum=uint8_t(sum+v.at(i));
    v.at(at)=uint8_t(0-sum);
}
std::vector<uint8_t> table(const char* signature,size_t n) {
    std::vector<uint8_t> v(n);std::memcpy(v.data(),signature,4);
    put(v,4,n,4);v[8]=1;fix(v,9,n);return v;
}
std::vector<uint8_t> rsdp(bool x) {
    std::vector<uint8_t> v(x?36:20);std::memcpy(v.data(),"RSD PTR ",8);
    put(v,16,0x1000,4);v[15]=x?2:0;
    if(x){put(v,20,36,4);put(v,24,0x1000,8);}
    fix(v,8,20);if(x)fix(v,32,v.size());return v;
}
std::vector<uint8_t> handoff(std::vector<uint8_t> v,bool x) {
    const size_t tag=(8+v.size()+7)&~size_t(7);
    std::vector<uint8_t> b(8+tag+8);
    put(b,0,b.size(),4);put(b,8,x?15:14,4);put(b,12,8+v.size(),4);
    std::memcpy(b.data()+16,v.data(),v.size());put(b,b.size()-4,8,4);
    return b;
}
struct Memory final:Reader {
    struct Entry {uint64_t addr;std::vector<uint8_t> data;};
    std::vector<Entry> spans;
    uint32_t reads=0;
    uint64_t ceiling=0x100000;
    bool Read(uint64_t a,uint8_t* out,uint32_t n) override {
        ++reads;assert(Span(a,n));assert(a<ceiling && n<=ceiling-a); // never dereference DRHD/IVHD aperture
        for(const auto& e:spans) if(a>=e.addr && a-e.addr<=e.data.size() &&
           n<=e.data.size()-(a-e.addr)){
            std::memcpy(out,e.data.data()+a-e.addr,n);return true;}
        return false;
    }
};
Memory fixture(bool x,bool intel,bool amd) {
    Memory m;auto root=table(x?"XSDT":"RSDT",36+(intel+amd)*(x?8:4));
    size_t off=36;
    if(intel){
        put(root,off,0x2000,x?8:4);off+=x?8:4;
        auto d=table("DMAR",64);d[36]=47;put(d,50,16,2);d[52]=1;put(d,56,0xfed90000,8);
        fix(d,9,d.size());m.spans.push_back({0x2000,d});
    }
    if(amd){
        put(root,off,0x3000,x?8:4);
        auto v=table("IVRS",72);v[48]=0x10;put(v,50,24,2);put(v,56,0xfed80000,8);
        fix(v,9,v.size());m.spans.push_back({0x3000,v});
    }
    fix(root,9,root.size());m.spans.push_back({0x1000,root});return m;
}
// Add a header-only unrelated table to the existing root. Its declared
// extent (not how many bytes the synthetic reader stores) is what matters.
void append_header(Memory& m,bool x,uint64_t address,uint32_t extent,bool accessible=true) {
    auto& root=m.spans.back().data;
    const unsigned step=x?8:4;
    const auto old=root.size();root.resize(old+step);
    put(root,old,address,step);put(root,4,root.size(),4);fix(root,9,root.size());
    if(accessible) {
        auto bytes=table("TEST",Header);put(bytes,4,extent,4);
        m.spans.insert(m.spans.begin(),{address,bytes});
    }
}
// Deterministic mutations at a specified read, never actual MMIO.
struct ChangingReader final:Reader {
    Memory& source;
    uint64_t address;
    uint32_t length,when,seen=0;
    std::function<void()> change;
    ChangingReader(Memory& m,uint64_t a,uint32_t n,uint32_t nth,std::function<void()> f)
        :source(m),address(a),length(n),when(nth),change(f){}
    bool Read(uint64_t a,uint8_t* out,uint32_t n) override {
        if(a==address&&n==length&&++seen==when)change();
        return source.Read(a,out,n);
    }
};
void iommu_directory_tests() {
    uint8_t scratch[MaxTable];
    DmarSnapshot intel{};
    IvrsSnapshot amd{};
    for(bool x:{false,true}) {
        const Rsdp root{State::Advertised,0x1000,x};
        auto expect=[&](Reader& m,State state) {
            // Previous valid snapshots may not survive a failed/incomplete scan.
            intel.length=64;amd.length=72;
            const auto r=Discover(m,root,scratch,sizeof scratch,&intel,&amd);
            assert(r.state==state);
            if(state!=State::Advertised)assert(!intel.length&&!amd.length);
            return r;
        };
        {
            auto m=fixture(x,true,false);
            append_header(m,x,0x2040,Header); // exact adjacency
            auto r=expect(m,State::Advertised);
            assert(r.tables==2&&intel.length==64&&!amd.length);
            // No read of an unrelated body, even if its length exceeds the
            // stored header; only bounded numeric extent validation.
            m=fixture(x,true,false);
            append_header(m,x,0x3000,0x1000);
            r=expect(m,State::Advertised);
            assert(r.tables==2&&intel.length==64);
        }
        {
            auto m=fixture(x,true,false);
            append_header(m,x,0x2020,Header); // child begins within DMAR
            expect(m,State::Invalid);
            m=fixture(x,true,false);
            append_header(m,x,0x1f00,0x140); // earlier child extends into DMAR
            expect(m,State::Invalid);
            m=fixture(x,true,false);
            append_header(m,x,0x3000,0x1000);
            append_header(m,x,0x3500,Header); // two unrelated children alias
            expect(m,State::Invalid);
        }
        {
            auto m=fixture(x,true,false);
            append_header(m,x,0xf00,0x140); // extent reaches root
            expect(m,State::Invalid);
            m=fixture(x,true,false);
            append_header(m,x,0x3000,Header-1);
            expect(m,State::Invalid);
            m=fixture(x,true,false);
            append_header(m,x,0x3000,0xffffffffu);
            expect(m,State::Invalid);
            m=fixture(x,true,false);
            append_header(m,x,0x3000,Header,false);
            expect(m,State::Incomplete);
        }
        {
            auto m=fixture(x,true,true);
            auto r=expect(m,State::Advertised);
            assert(r.dmar&&r.ivrs&&intel.length==64&&amd.length==72);
            // Second target header valid but its full body is inaccessible.
            m.spans[1].data.resize(Header);
            expect(m,State::Incomplete);
            m=fixture(x,true,true);
            m.spans[1].data[55]^=1; // second body checksum invalid
            expect(m,State::Invalid);
        }
        {
            // Validate root order independence for extent collisions.
            auto m=fixture(x,false,true);
            append_header(m,x,0x2f00,0x200);
            auto& rt=m.spans.back().data;
            const unsigned step=x?8:4;
            for(unsigned k=0;k<step;++k)std::swap(rt[36+k],rt[36+step+k]);
            fix(rt,9,rt.size());
            expect(m,State::Invalid);
        }
        {
            // A valid-checksum root whose directory order changes must fail;
            // both target bodies have valid original headers and checksums.
            auto m=fixture(x,true,true);
            ChangingReader reordered(m,0x2000,64,1,[&](){
                auto& rt=m.spans.back().data;const unsigned step=x?8:4;
                for(unsigned i=0;i<step;++i)std::swap(rt[36+i],rt[36+step+i]);
                fix(rt,9,rt.size());
            });
            expect(reordered,State::Invalid);
            // The first short header and subsequent full root must agree.
            m=fixture(x,true,false);
            ChangingReader changed_root(m,0x1000,uint32_t(m.spans.back().data.size()),1,[&](){
                auto& rt=m.spans.back().data;rt[10]^=1;fix(rt,9,rt.size());
            });
            expect(changed_root,State::Invalid);
            // A disappearing final root read is incomplete, not absence.
            m=fixture(x,true,false);
            ChangingReader missing_root(m,0x1000,uint32_t(m.spans.back().data.size()),2,[&](){
                m.spans.pop_back();
            });
            expect(missing_root,State::Incomplete);
        }
        {
            auto m=fixture(x,true,false);
            append_header(m,x,0x3000,Header);
            ChangingReader unrelated(m,0x2000,64,1,[&](){
                m.spans[0].data[0]='X'; // extent unchanged, signature differs
            });
            expect(unrelated,State::Invalid);
            m=fixture(x,true,false);
            append_header(m,x,0x3000,Header);
            ChangingReader resized(m,0x2000,64,1,[&](){put(m.spans[0].data,4,0x100,4);});
            expect(resized,State::Invalid);
            // Target changes between header and body, still valid checksum.
            m=fixture(x,true,false);
            ChangingReader changed_target(m,0x2000,64,1,[&](){
                auto& t=m.spans[0].data;t[37]^=1;fix(t,9,t.size());
            });
            expect(changed_target,State::Invalid);
            // A late unavailable target header invalidates both snapshots.
            m=fixture(x,true,true);
            ChangingReader missing_child(m,0x2000,Header,2,[&](){
                m.spans.erase(m.spans.begin());
            });
            expect(missing_child,State::Incomplete);
        }
        {
            // No-target root must also pass its final exact directory read.
            auto m=fixture(x,false,false);
            append_header(m,x,0x3000,Header);
            ChangingReader missing(m,0x3000,Header,2,[&](){
                m.spans.erase(m.spans.begin());
            });
            expect(missing,State::Incomplete);
            m=fixture(x,false,false);append_header(m,x,0x3000,Header);
            const auto stable=expect(m,State::Absent);
            assert(stable.tables==1 && m.reads==5);
        }
    }
    std::puts("IOMMU ACPI directory: full child extents, stable root and relevant child headers, all-or-nothing snapshots PASS");
}
std::vector<uint8_t> drhd(uint64_t addr,bool all,uint16_t segment,std::vector<uint8_t> scope={}) {
    std::vector<uint8_t> v(16+scope.size());put(v,2,v.size(),2);
    v[4]=all?1:0;put(v,6,segment,2);put(v,8,addr,8);
    std::copy(scope.begin(),scope.end(),v.begin()+16);return v;
}
std::vector<uint8_t> rmrr(uint64_t first,uint64_t last,std::vector<uint8_t> scope) {
    std::vector<uint8_t> v(24+scope.size());put(v,0,1,2);put(v,2,v.size(),2);
    put(v,8,first,8);put(v,16,last,8);
    std::copy(scope.begin(),scope.end(),v.begin()+24);return v;
}
std::vector<uint8_t> scope(uint8_t kind,uint8_t bus,std::vector<uint8_t> path) {
    std::vector<uint8_t> v(6+path.size());v[0]=kind;v[1]=uint8_t(v.size());v[5]=bus;
    std::copy(path.begin(),path.end(),v.begin()+6);return v;
}
void requester_tests() {
    namespace pci=kos::drivers::gpu::native_pci;
    pci::BridgeTable bridges;
    bridges.Add({0,5,0,1,2,true,{},{}});
    bridges.Add({1,3,0,2,2,true,{},{}});
    pci::Device d{};d.bus=2;d.slot=4;d.function=1;
    const auto exact=scope(1,0,{5,0,3,0,4,1});
    const auto other=scope(1,0,{5,0,3,0,4,0});
    const auto subtree=scope(2,0,{5,0});
    const auto unknown=scope(1,0,{8,0,4,1});
    auto explicit_unit=drhd(0xfed90000,false,0,exact);
    auto fallback=drhd(0xfed91000,true,0);
    auto reserved=rmrr(0x200000,0x20ffff,exact);
    auto wide=rmrr(0x100000000ull,0x100000fffULL,subtree);
    DmarSnapshot snap{};
    Result result{};result.state=State::Advertised;result.dmar=true;
    auto inspect=[&](std::initializer_list<std::vector<uint8_t>> records,const pci::BridgeTable& topology) {
        auto t=table("DMAR",48);t[36]=47;
        for(const auto& record:records) t.insert(t.end(),record.begin(),record.end());
        put(t,4,t.size(),4);fix(t,9,t.size());
        snap.length=t.size();std::memcpy(snap.bytes,t.data(),t.size());
        return Requester(result,snap,topology,d);
    };
    auto r=inspect({fallback,explicit_unit,reserved,wide},bridges);
    assert(r.state==RequesterState::Explicit && r.reserved==2 && r.above4g==1);
    r=inspect({drhd(0xfed90000,false,0,subtree)},bridges);
    assert(r.state==RequesterState::Explicit && !r.reserved);
    r=inspect({drhd(0xfed90000,false,0,other),fallback,reserved},bridges);
    assert(r.state==RequesterState::IncludeAll && r.reserved==1);
    r=inspect({drhd(0xfed90000,false,0,other)},bridges);
    assert(r.state==RequesterState::Unassigned);
    r=inspect({explicit_unit,drhd(0xfed91000,false,0,subtree)},bridges);
    assert(r.state==RequesterState::Ambiguous);
    assert(inspect({fallback,drhd(0xfed92000,true,0)},bridges).state==RequesterState::Ambiguous);
    assert(inspect({explicit_unit,explicit_unit},bridges).state==RequesterState::Ambiguous);
    assert(inspect({fallback,drhd(0xfed90000,false,0,unknown)},bridges).state==RequesterState::Incomplete);
    assert(inspect({drhd(0xfed92000,true,1),explicit_unit},bridges).state==RequesterState::Explicit);
    assert(inspect({drhd(0xfed93000,true,1)},bridges).state==RequesterState::Unassigned);
    assert(inspect({fallback,rmrr(0x200001,0x20ffff,exact)},bridges).state==RequesterState::Incomplete);
    assert(inspect({drhd(0xfed92000,true,0,exact)},bridges).state==RequesterState::Incomplete);
    assert(inspect({fallback,rmrr(0x200000,0x20ffff,other)},bridges).reserved==0);
    auto bad=bridges;bad.Reject();
    assert(inspect({fallback},bad).state==RequesterState::Incomplete);
    bad=bridges;bad.Add({0,6,0,1,2,true,{},{}});
    assert(inspect({fallback},bad).state==RequesterState::Incomplete);
    r=inspect({explicit_unit},bridges);assert(r.state==RequesterState::Explicit);
    snap.bytes[9]^=1;assert(Requester(result,snap,bridges,d).state==RequesterState::Incomplete);
    result.ivrs=true;assert(Requester(result,snap,bridges,d).state==RequesterState::Unsupported);
    result.state=State::Incomplete;assert(Requester(result,snap,bridges,d).state==RequesterState::Unavailable);
    std::puts("DMAR requester: endpoint, nested bridge, include-all precedence, RMRR, ambiguous/incomplete routing PASS");
}

namespace defs=kos::drivers::gpu::native_acpi_def;
Memory definition_fixture(bool x,bool ext,unsigned ssdts=2) {
    Memory m;
    auto root=table(x?"XSDT":"RSDT",36+(1+ssdts)*(x?8:4));
    const unsigned step=x?8:4;
    auto fadt=table("FACP",ext?244:116);
    if(ext) {
        fadt[8]=3;
        // An unusable legacy pointer MUST NOT be dereferenced when X_DSDT is set.
        put(fadt,40,0xfed80000,4);
        put(fadt,140,0x10000,8);
    } else put(fadt,40,0x10000,4);
    fix(fadt,9,fadt.size());
    auto dsdt=table("DSDT",64);dsdt[8]=2;dsdt[40]=0x42;fix(dsdt,9,dsdt.size());
    // Put SSDTs before and after the FADT to prove root order is retained
    // but the DSDT is always the first block in the snapshot.
    put(root,36+(ssdts?step:0),0x2000,step);
    unsigned root_index=0;
    for(unsigned i=0;i<ssdts;++i) {
        if(i==1)++root_index;
        const uint64_t address=0x20000+i*0x1000;
        put(root,36+root_index++*step,address,step);
        auto ssdt=table("SSDT",48);ssdt[40]=uint8_t(i+1);fix(ssdt,9,ssdt.size());
        m.spans.push_back({address,ssdt});
    }
    fix(root,9,root.size());
    m.spans.push_back({0x1000,root});m.spans.push_back({0x2000,fadt});
    m.spans.push_back({0x10000,dsdt});
    return m;
}
std::vector<uint8_t>& At(Memory& m,uint64_t address) {
    for(auto& e:m.spans)if(e.addr==address)return e.data;
    assert(false);return m.spans[0].data;
}
void definition_tests() {
    uint8_t scratch[MaxTable];
    defs::Snapshot snap{};
    const auto x=ParseRsdp(rsdp(true).data(),36,true);
    const auto old=ParseRsdp(rsdp(false).data(),20,false);
    auto m=definition_fixture(true,true);
    auto e=defs::DiscoverDefinitions(m,x,scratch,sizeof scratch,&snap);
    assert(e.state==State::Advertised&&e.extended_pointer&&e.fadt&&e.dsdt_bytes==64&&e.ssdt_count==2&&e.ssdt_bytes==96);
    assert(snap.complete&&snap.used==160&&snap.count==3);
    assert(snap.blocks[0].dsdt&&snap.blocks[0].offset==0&&snap.blocks[0].length==64&&snap.bytes[40]==0x42);
    assert(!snap.blocks[1].dsdt&&snap.blocks[1].offset==64&&snap.bytes[64+40]==1);
    assert(!snap.blocks[2].dsdt&&snap.blocks[2].offset==112&&snap.bytes[112+40]==2);
    m=definition_fixture(false,false,0);
    e=defs::DiscoverDefinitions(m,old,scratch,sizeof scratch,&snap);
    assert(e.state==State::Advertised&&!e.extended_pointer&&snap.complete&&snap.count==1&&snap.used==64);
    auto denied=[&](State expected,Rsdp rp={State::Advertised,0x1000,true}) {
        auto y=defs::DiscoverDefinitions(m,rp,scratch,sizeof scratch,&snap);
        assert(y.state==expected&&!snap.complete&&!snap.count&&!snap.used);
    };
    m=fixture(true,false,false);denied(State::Absent);
    m=definition_fixture(true,true);At(m,0x2000)[9]^=1;denied(State::Invalid);
    m=definition_fixture(true,true);At(m,0x10000)[9]^=1;denied(State::Invalid);
    m=definition_fixture(true,true);At(m,0x21000)[9]^=1;denied(State::Invalid);
    m=definition_fixture(true,true);At(m,0x1000)[9]^=1;denied(State::Invalid);
    m=definition_fixture(true,true);auto& root=At(m,0x1000);
    put(root,36+16,0x2000,8);fix(root,9,root.size());denied(State::Invalid);
    m=definition_fixture(true,true);auto& f=At(m,0x2000);
    put(f,140,0x100000000ull,8);put(f,40,0x10000,4);fix(f,9,f.size());denied(State::Incomplete);
    m=definition_fixture(true,true);put(At(m,0x2000),140,0x2000,8);fix(At(m,0x2000),9,At(m,0x2000).size());denied(State::Invalid);
    m=definition_fixture(true,true);put(At(m,0x2000),140,0x1000,8);fix(At(m,0x2000),9,At(m,0x2000).size());denied(State::Invalid);
    m=definition_fixture(true,true);put(At(m,0x2000),140,0x20000,8);fix(At(m,0x2000),9,At(m,0x2000).size());denied(State::Invalid);
    m=definition_fixture(true,true);At(m,0x21000).resize(36);denied(State::Incomplete);
    m=definition_fixture(true,true);At(m,0x10000).resize(36);denied(State::Incomplete);
    m=definition_fixture(true,true);At(m,0x2000)=table("FACP",116);At(m,0x2000)[8]=3;fix(At(m,0x2000),9,116);denied(State::Invalid);
    m=definition_fixture(true,true);At(m,0x2000)=table("FACP",44);denied(State::Invalid);
    m=definition_fixture(true,true);At(m,0x10000)=table("APIC",64);denied(State::Invalid);
    m=definition_fixture(true,true);At(m,0x20000)=table("DSDT",48);denied(State::Invalid);
    m=definition_fixture(true,true);At(m,0x20000)=table("FACP",116);denied(State::Invalid);
    m=definition_fixture(true,true,defs::MaxBlocks);denied(State::Incomplete);
    // Capacity limit with nonoverlapping extents.
    m=definition_fixture(true,true);
    put(At(m,0x1000),36,0x30000,8);put(At(m,0x1000),52,0x50000,8);fix(At(m,0x1000),9,At(m,0x1000).size());
    for(auto& v:m.spans)if(v.addr==0x20000){v.addr=0x30000;v.data=table("SSDT",MaxTable);}
    else if(v.addr==0x21000){v.addr=0x50000;v.data=table("SSDT",MaxTable);}
    denied(State::Incomplete);
    m=definition_fixture(true,true);e=defs::DiscoverDefinitions(m,x,scratch,sizeof scratch,&snap);assert(snap.complete);
    denied(State::Missing,{});denied(State::Invalid,{State::Invalid});
    std::puts("ACPI definitions: FADT, DSDT/SSDT order, extended pointer, bounds, alias denial and all-or-nothing snapshot PASS (AML not executed)");
}
}
int main(int argc,char** argv) {
    if(argc==4 || argc==5) {
        // Read a bounded snapshot of tables supplied by an isolated QEMU
        // BIOS. The host runner never supplies remapping-register memory.
        std::ifstream in(argv[1],std::ios::binary);
        assert(in);
        uint8_t h[36]{};in.read(reinterpret_cast<char*>(h),36);assert(in);
        const auto r=ParseRsdp(h,sizeof h,h[15]>=2);
        Memory m;m.ceiling=128ull*1024*1024;
        for(uint32_t count=0;;++count) {
            uint8_t entry[12];in.read(reinterpret_cast<char*>(entry),12);
            if(in.gcount()==0 && in.eof()) break;
            assert(in && count<MaxTables+2);
            const uint64_t address=U64(entry);const uint32_t size=U32(entry+8);
            assert(size && size<=MaxTable && address<m.ceiling && size<=m.ceiling-address);
            std::vector<uint8_t> v(size);in.read(reinterpret_cast<char*>(v.data()),size);assert(in);
            m.spans.push_back({address,v});
        }
        uint8_t buffer[MaxTable];
        DmarSnapshot saved_dmar{};
        IvrsSnapshot saved_ivrs{};
        const auto out=Discover(m,r,buffer,sizeof buffer,&saved_dmar,&saved_ivrs);
        std::printf("QEMU %s ACPI: %s DMAR=%u IVRS=%u, not isolation authority\n",
            argv[2],Name(out.state),unsigned(out.intel_units),unsigned(out.amd_units));
        bool intel=std::strcmp(argv[2],"intel")==0, amd=std::strcmp(argv[2],"amd")==0;
        assert(out.state==State::Advertised);
        assert((intel && saved_dmar.length>=48 && Sum0(saved_dmar.bytes,saved_dmar.length)) || (amd && !saved_dmar.length));
        assert((intel && out.dmar && out.intel_units && !out.ivrs) ||
               (amd && out.ivrs && out.amd_units && !out.dmar));
        if(amd) {
            assert(saved_ivrs.length>=48 && Sum0(saved_ivrs.bytes,saved_ivrs.length));
            const auto rid=std::strtoul(argv[3],nullptr,10);assert(rid<=0xffff && !(rid>>8));
            kos::drivers::gpu::native_pci::Device d{};d.slot=uint8_t((rid>>3)&31);d.function=uint8_t(rid&7);
            const auto match=AmdRequester(out,saved_ivrs,{},d);
            std::printf("QEMU AMD VGA requester: %s IVMD=%u; not authority\n",
                AmdRequesterName(match.state),unsigned(match.reserved));
            assert(match.state==AmdRequesterState::Explicit || match.state==AmdRequesterState::All);
        } else assert(!saved_ivrs.length);
        const auto ecam=kos::drivers::gpu::native_mcfg::Discover(m,r,buffer,sizeof buffer);
        assert(ecam.state==State::Advertised && ecam.count>=1);
        assert(ecam.Bus(0,0)==kos::drivers::gpu::native_mcfg::BusState::Listed);
        const auto& a=ecam.entries[0];
        assert(ecam.Overlap(a.first,4096)==kos::drivers::gpu::native_mcfg::OverlapState::Overlap);
        std::printf("QEMU %s MCFG: %u allocations, segment 0 bus 0 listed, ECAM overlap detected, not mapped\n",
            argv[2],ecam.count);
        defs::Snapshot definitions{};
        const auto de=defs::DiscoverDefinitions(m,r,buffer,sizeof buffer,&definitions);
        assert(de.state==State::Advertised && de.fadt && de.dsdt_bytes>Header && definitions.complete);
        assert(definitions.count==1+de.ssdt_count && definitions.used==de.dsdt_bytes+de.ssdt_bytes);
        assert(definitions.blocks[0].dsdt && Same(definitions.bytes,"DSDT",4));
        std::printf("QEMU %s ACPI definitions: DSDT=%u SSDT=%u; validated envelopes, AML not executed\n",
             argv[2],unsigned(de.dsdt_bytes),unsigned(de.ssdt_count));
        const auto rid=std::strtoul(argv[3],nullptr,10);assert(rid<=0xffff && !(rid>>8));
        kos::drivers::gpu::native_pci::Device target{};target.slot=uint8_t((rid>>3)&31);target.function=uint8_t(rid&7);
        namespace reservations=kos::drivers::gpu::native_dma_reservations;
        const auto exclusions=reservations::Inspect(out,saved_dmar,saved_ivrs,{},target);
        if(intel) {
            // QEMU supplies an IOAPIC scope with non-PCI bus 255.
            // That unresolved special requester cannot supply complete
            // segment-zero reservation evidence. Do not ignore it.
            dma_reservation_tests::Denied(exclusions,reservations::State::Incomplete);
        } else {
            assert(exclusions.state==reservations::State::Declared);
            assert(exclusions.requester==rid && exclusions.unit_offset>=48);
        }
        std::printf("QEMU %s DMA requester reservations: %s, %u records, %u normalized ranges; not authority\n",
            argv[2],reservations::Name(exclusions.state),exclusions.records,exclusions.count);
        if(argc==5) {
            const auto peer_rid=std::strtoul(argv[4],nullptr,10);
            assert(peer_rid<=0xffff && !(peer_rid>>8) && peer_rid!=rid);
            // Two endpoints identified by QMP, deliberately a pair fixture,
            // not a claim that the entire virtual PCI inventory is complete.
            namespace units=kos::drivers::gpu::native_dma_peer_units;
            target.vendor=0x1234;target.device=0x1111;
            const auto peer=peer_tests::DeviceAt(0,uint8_t((peer_rid>>3)&31),uint8_t(peer_rid&7));
            units::pci::EndpointTable pair{};pair.Add(target,{});pair.Add(peer,{});
            const auto comparison=units::Inspect(out,saved_dmar,saved_ivrs,pair,{},target);
            if(intel)dma_peer_unit_tests::Check(comparison,units::State::Incomplete,
                                               reservations::State::Incomplete,1,0,0,0,1);
            else dma_peer_unit_tests::Check(comparison,units::State::Compared,
                                           reservations::State::Declared,1,1,0,0,0);
            std::printf("QEMU %s two-requester unit comparison: %s same=%u unknown=%u; not isolation authority\n",
                        argv[2],units::Name(comparison.state),comparison.same,comparison.unknown);
        }
        const auto roots=static_root_tests::sr::Inspect(definitions);
        assert(roots.state==static_root_tests::sr::State::Unsupported && roots.count==0);
        std::printf("QEMU %s static AML profile: unsupported, no root candidates; AML not executed\n",argv[2]);
        return 0;
    }
    assert(argc==1);
    static_root_tests::Run();
    root_cross_tests::Run();
    dma_reservation_tests::Run();
    dma_peer_unit_tests::Run();
    definition_tests();
    iommu_directory_tests();
    requester_tests();
    ivrs_tests::Run();
    mcfg_tests::Run();
    uint8_t scratch[MaxTable];
    auto old=handoff(rsdp(false),false), newer=handoff(rsdp(true),true);
    assert(Handoff(old.data(),old.size()).root==0x1000);
    assert(Handoff(newer.data(),newer.size()).xsdt);
    auto malformed=newer;malformed[16+32]^=1;
    assert(Handoff(malformed.data(),malformed.size()).state==State::Invalid);
    malformed=newer;put(malformed,12,0xffffffff,4);
    assert(Handoff(malformed.data(),malformed.size()).state==State::Invalid);
    auto r=Handoff(newer.data(),newer.size());
    auto m=fixture(true,true,false);
    DmarSnapshot snap{};
    auto info=Discover(m,r,scratch,sizeof scratch,&snap);
    assert(snap.length==64 && Sum0(snap.bytes,snap.length));
    assert(info.state==State::Advertised && info.dmar && info.intel_units==1 && !info.ivrs);
    m=fixture(false,false,true);
    info=Discover(m,Handoff(old.data(),old.size()),scratch,sizeof scratch);
    assert(info.state==State::Advertised && info.ivrs && info.amd_units==1 && !info.dmar);
    m=fixture(true,false,false);assert(Discover(m,r,scratch,sizeof scratch,&snap).state==State::Absent && !snap.length);
    m=fixture(true,true,false);m.spans.erase(m.spans.begin());
    assert(Discover(m,r,scratch,sizeof scratch).state==State::Incomplete);
    m=fixture(true,true,false);m.spans[0].data[55]^=1;
    assert(Discover(m,r,scratch,sizeof scratch).state==State::Invalid);
    m=fixture(true,true,false);put(m.spans[0].data,50,0,2);fix(m.spans[0].data,9,64);
    assert(Discover(m,r,scratch,sizeof scratch).state==State::Invalid);
    m=fixture(true,true,false);put(m.spans[0].data,56,0xfed90001,8);fix(m.spans[0].data,9,64);
    assert(Discover(m,r,scratch,sizeof scratch).state==State::Invalid);
    m=fixture(true,true,true);put(m.spans.back().data,44,0x2000,8);fix(m.spans.back().data,9,52);
    assert(Discover(m,r,scratch,sizeof scratch).state==State::Invalid);
    m=fixture(true,true,false);put(m.spans.back().data,36,0x100000000ull,8);fix(m.spans.back().data,9,44);
    assert(Discover(m,r,scratch,sizeof scratch).state==State::Incomplete);
    m=fixture(true,true,false);const auto prior=m.reads;
    assert(Discover(m,{State::Advertised,0x100000000ull,true},scratch,sizeof scratch).state==State::Inaccessible);
    assert(m.reads==prior);
    m=fixture(true,false,true);put(m.spans.front().data,50,23,2);fix(m.spans.front().data,9,72);
    assert(Discover(m,r,scratch,sizeof scratch).state==State::Invalid);
    kos::memory::boot_map::Map map;
    assert(map.Add(0x100000,0x100000,1)&&map.Add(0x300000,0x10000,3)&&map.Add(0x400000,0x10000,4)&&map.Finish());
    assert(map.AcpiRange(0x300000,36)&&map.AcpiRange(0x400000,65536));
    assert(!map.AcpiRange(0x200000,36)&&!map.AcpiRange(0x30fff0,32)&&!map.AcpiRange(0x100000,36));
    assert(map.Add(0x300020,16,2));assert(!map.AcpiRange(0x300000,64));
    assert(!map.AcpiRange(0xfffffff0,36));
    std::puts("IOMMU firmware: bounded ACPI handoff/root, DMAR and IVRS envelopes, checksum, range, incomplete evidence; no DMA authority PASS");
}
