#include <drivers/gpu/native_iommu_firmware.hpp>
#include "test_native_iommu_amd_requester.hpp"
#include <cstdlib>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include <fstream>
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
}
int main(int argc,char** argv) {
    if(argc==4) {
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
            assert(in && count<MaxTables+1);
            const uint64_t address=U64(entry);const uint32_t size=U32(entry+8);
            assert(size && size<=MaxTable && address<m.ceiling && size<=m.ceiling-address);
            std::vector<uint8_t> v(size);in.read(reinterpret_cast<char*>(v.data()),size);assert(in);
            m.spans.push_back({address,v});
        }
        uint8_t buffer[MaxTable];
        IvrsSnapshot saved{};
        const auto out=Discover(m,r,buffer,sizeof buffer,&saved);
        std::printf("QEMU %s ACPI: %s DMAR=%u IVRS=%u, not isolation authority\n",
            argv[2],Name(out.state),unsigned(out.intel_units),unsigned(out.amd_units));
        bool intel=std::strcmp(argv[2],"intel")==0, amd=std::strcmp(argv[2],"amd")==0;
        assert(out.state==State::Advertised);
        assert((intel && out.dmar && out.intel_units && !out.ivrs) ||
               (amd && out.ivrs && out.amd_units && !out.dmar));
        if(amd) {
            assert(saved.length>=48 && Sum0(saved.bytes,saved.length));
            const auto rid=std::strtoul(argv[3],nullptr,10);assert(rid<=0xffff && !(rid>>8));
            kos::drivers::gpu::native_pci::Device d{};d.slot=uint8_t((rid>>3)&31);d.function=uint8_t(rid&7);
            const auto match=AmdRequester(out,saved,{},d);
            std::printf("QEMU AMD VGA requester: %s IVMD=%u; not authority\n",
                AmdRequesterName(match.state),unsigned(match.reserved));
            assert(match.state==AmdRequesterState::Explicit || match.state==AmdRequesterState::All);
        } else assert(!saved.length);
        return 0;
    }
    assert(argc==1);
    ivrs_tests::Run();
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
    auto info=Discover(m,r,scratch,sizeof scratch);
    assert(info.state==State::Advertised && info.dmar && info.intel_units==1 && !info.ivrs);
    m=fixture(false,false,true);
    info=Discover(m,Handoff(old.data(),old.size()),scratch,sizeof scratch);
    assert(info.state==State::Advertised && info.ivrs && info.amd_units==1 && !info.dmar);
    m=fixture(true,false,false);assert(Discover(m,r,scratch,sizeof scratch).state==State::Absent);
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
