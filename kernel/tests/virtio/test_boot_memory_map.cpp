#include <memory/boot_memory_map.hpp>
#include <cassert>
#include <cstdio>
#include <vector>
using namespace kos::memory::boot_map;
using Bytes=std::vector<uint8_t>;
static void u32(Bytes& b,uint32_t v) { for (unsigned i=0;i<4;++i)b.push_back(uint8_t(v>>(8*i))); }
static void u64(Bytes& b,uint64_t v) { u32(b,uint32_t(v));u32(b,uint32_t(v>>32)); }
static void entry(Bytes& b,uint64_t first,uint64_t size,uint32_t type,bool v1) {
    if(v1)u32(b,20);
    u64(b,first);u64(b,size);u32(b,type);
    if(!v1)u32(b,0);
}
static void finish(Bytes& b) {
    u32(b,0);u32(b,8);
    const auto n=uint32_t(b.size());for(unsigned i=0;i<4;++i)b[i]=uint8_t(n>>(8*i));
}
static Bytes v2() {
    Bytes b;u32(b,0);u32(b,0);
    u32(b,6);u32(b,16+3*24);u32(b,24);u32(b,0);
    entry(b,0x1000,0x8000,1,false);
    entry(b,0x4001,5,2,false);
    entry(b,0x100000000ull,0x1000,1,false);
    u32(b,3);u32(b,16);u32(b,0x6000);u32(b,0x7000);
    finish(b);return b;
}
static bool enabled(const uint32_t* b,unsigned page) {return (b[page>>5]>>(page&31))&1u;}
int main() {
    Map map;
    Bytes b;
    // Unsorted entries, overlap, partial pages, gaps and high addresses.
    entry(b,0x4001,5,2,true);
    entry(b,0x1001,0x7ffe,1,true);
    entry(b,0x100000000ull,0x9000,1,true);
    assert(map.ParseV1(b.data(),b.size())==Status::Valid);
    uint32_t eligible[1]{};
    Eligibility(map,eligible,16);
    for(unsigned i=0;i<16;++i)
        assert(enabled(eligible,i)==(i>=2 && i<=7 && i!=4));
    assert(map.RamOverlap(0x4000,0x1000));
    assert(!map.RamOverlap(0xf000,0x1000));
    assert(map.RamOverlap(0xffffffffull,2));
    Paint(eligible,16,0x2001,0x2002,false);assert(!enabled(eligible,2));
    Paint(eligible,16,0x100000000ull,0x100001000ull,false);
    assert(enabled(eligible,3));
    // Malformed/truncated V1 never leaves a valid map.
    auto bad=b;bad[0]=19;assert(map.ParseV1(bad.data(),bad.size())==Status::Invalid && !map.valid);
    assert(map.RamOverlap(0xf000,4096));
    assert(map.ParseV1(b.data(),b.size()-1)==Status::Invalid);
    Bytes overflow;entry(overflow,~uint64_t(0)-15,32,1,true);
    assert(map.ParseV1(overflow.data(),overflow.size())==Status::Invalid);
    Bytes too_many;for(unsigned i=0;i<MaxEntries+1;++i)entry(too_many,0x1000,0x1000,1,true);
    assert(map.ParseV1(too_many.data(),too_many.size())==Status::Invalid);
    // V2 excludes module and reserved pages regardless of ordering.
    auto m=v2();assert(map.ParseV2(m.data(),m.size())==Status::Valid);
    Eligibility(map,eligible,16);
    for(unsigned i=0;i<16;++i)
        assert(enabled(eligible,i)==(i>=1 && i<=8 && i!=4 && i!=6));
    assert(map.RamOverlap(0x6000,4096));
    auto invalid=m;invalid[16]=16;assert(map.ParseV2(invalid.data(),invalid.size())==Status::Invalid);
    invalid=m;invalid[20]=1;assert(map.ParseV2(invalid.data(),invalid.size())==Status::Invalid);
    invalid=m;invalid[12]=7;assert(map.ParseV2(invalid.data(),invalid.size())==Status::Invalid);
    invalid=m;invalid[invalid.size()-8]=1;assert(map.ParseV2(invalid.data(),invalid.size())==Status::Invalid);
    invalid=m;invalid[0]=0;assert(map.ParseV2(invalid.data(),invalid.size())==Status::Invalid);
    Bytes duplicate(m.begin(),m.begin()+8);
    duplicate.insert(duplicate.end(),m.begin()+8,m.begin()+8+88);
    duplicate.insert(duplicate.end(),m.begin()+8,m.begin()+8+88);
    finish(duplicate);
    assert(map.ParseV2(duplicate.data(),duplicate.size())==Status::Invalid);
    assert(map.ParseV2(m.data(),m.size()-1)==Status::Invalid);
    Bytes missing;u32(missing,0);u32(missing,0);finish(missing);
    assert(map.ParseV2(missing.data(),missing.size())==Status::Missing && !map.valid);
    Eligibility(map,eligible,16);assert(eligible[0]==0);
    // Full uppermost 32-bit physical page supported without wrap.
    Map limit;assert(limit.Add(0xfffff000ull,0x1000,1));assert(limit.Finish());
    assert(limit.RamOverlap(0xfffff000ull,0x1000));
    assert(!limit.RamOverlap(0xffffe000ull,0x1000));
    std::puts("boot memory map: MB1/MB2, holes, overlap, bounds, modules and fail-closed RAM exclusion PASS");
}
