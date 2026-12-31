#include <process/elf64_loader.hpp>
#include <cassert>
#include <cstdio>
#include <vector>
#include <cstddef>
namespace e = kos::elf64;
namespace v = kos::vm64;
using U8 = kos::common::uint8_t;
using U32 = kos::common::uint32_t;
using U64 = kos::common::uint64_t;
using Bytes = std::vector<U8>;

constexpr U64 text=0x400000, data=0x600000, guard=0x7ffffffdf000ull;
static void Put(Bytes& b, size_t off, U64 value, unsigned n) {
    for (unsigned i=0;i<n;++i) b.at(off+i)=U8(value>>(i*8));
}
static void Segment(Bytes& b,unsigned index,U32 type,U32 flags,U64 off,U64 va,
                    U64 filesz,U64 memsz,U64 align=4096) {
    const size_t h=64+index*56;
    Put(b,h,type,4); Put(b,h+4,flags,4); Put(b,h+8,off,8);
    Put(b,h+16,va,8); Put(b,h+24,0xdeadbeef,8); // ignored p_paddr
    Put(b,h+32,filesz,8); Put(b,h+40,memsz,8); Put(b,h+48,align,8);
}
static Bytes Image() {
    Bytes b(0x2010,0);
    b[0]=0x7f; b[1]='E'; b[2]='L'; b[3]='F'; b[4]=2; b[5]=1; b[6]=1;
    Put(b,16,2,2); Put(b,18,62,2); Put(b,20,1,4); Put(b,24,text+4,8);
    Put(b,32,64,8); Put(b,52,64,2); Put(b,54,56,2); Put(b,56,3,2);
    Segment(b,0,e::kLoad,e::kR|e::kX,0x1000,text,32,0x1000);
    Segment(b,1,e::kLoad,e::kR|e::kW,0x2000,data,16,0x1800);
    Segment(b,2,e::kStack,e::kR|e::kW,0,0,0,0,16);
    for (unsigned i=0;i<32;++i)b[0x1000+i]=U8(0x40+i);
    for (unsigned i=0;i<16;++i)b[0x2000+i]=U8(0xa0+i);
    return b;
}
static void Refuse(const Bytes& b,e::Result expected,U64 limit=guard) {
    e::Plan p{}; p.entry=1;p.count=1;
    assert(e::Parse(b.data(),b.size(),limit,p)==expected);
    assert(!p.count && !p.entry);
}
static void Validate() {
    auto b=Image();e::Plan p{};
    assert(e::Parse(b.data(),b.size(),guard,p)==e::Result::Ok);
    assert(p.entry==text+4&&p.count==2);
    assert(p.segments[0].address==text&&p.segments[0].mapped_bytes==4096);
    assert(p.segments[0].protection==(v::kUser|v::kExec|v::kRead));
    assert(p.segments[1].address==data&&p.segments[1].mapped_bytes==8192);
    assert(p.segments[1].protection==(v::kUser|v::kWrite|v::kRead));
    auto bad=b;bad.resize(8);Refuse(bad,e::Result::Truncated);
    bad=b;bad[4]=1;Refuse(bad,e::Result::WrongClass); // ELF32 explicit
    bad=b;bad[5]=2;Refuse(bad,e::Result::Header); // big-endian
    bad=b;bad[0]=0;Refuse(bad,e::Result::Header);
    bad=b;Put(bad,16,3,2);Refuse(bad,e::Result::Header); // ET_DYN
    bad=b;Put(bad,18,3,2);Refuse(bad,e::Result::Header); // i386
    bad=b;Put(bad,54,32,2);Refuse(bad,e::Result::Header);
    bad=b;Put(bad,56,0xffff,2);Refuse(bad,e::Result::Header);
    bad=b;Put(bad,32,~U64(7),8);Refuse(bad,e::Result::Truncated);
    bad=b;bad.resize(64+56*2);Refuse(bad,e::Result::Truncated);
    bad=b;bad.resize(0x200f);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+4,e::kR|e::kW|e::kX,4);Refuse(bad,e::Result::Unsupported);
    bad=b;Put(bad,64+4,e::kX,4);Refuse(bad,e::Result::Unsupported);
    bad=b;Put(bad,64+56*2,3,4);Refuse(bad,e::Result::Unsupported); // interpreter
    bad=b;Put(bad,64+56*2,2,4);Refuse(bad,e::Result::Unsupported); // dynamic
    bad=b;Put(bad,64+56*2,7,4);Refuse(bad,e::Result::Unsupported); // TLS
    bad=b;Put(bad,64+56*2+4,7,4);Refuse(bad,e::Result::Unsupported); // stack X
    bad=b;Put(bad,64+8,~U64(0xFFF),8);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+32,0x2000,8);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+40,~U64(0),8);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+16,0,8);Refuse(bad,e::Result::Range); // page zero
    bad=b;Put(bad,64+16,0xffff800000000000ull,8);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+16,0x800000000000ull,8);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+16,guard,8);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+16,text+1,8);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+48,0x3000,8);Refuse(bad,e::Result::Range);
    bad=b;Put(bad,64+56+16,text,8);Refuse(bad,e::Result::Overlap);
    bad=b;Put(bad,64+40,4097,8);Put(bad,64+56+16,text+4096,8);Refuse(bad,e::Result::Overlap);
    bad=b;Put(bad,24,data,8);Refuse(bad,e::Result::Entry);
    bad=b;Put(bad,24,text+32,8);Refuse(bad,e::Result::Entry);
    bad=b;Put(bad,64+40,e::kMaxMappedBytes,8);Put(bad,64+56+16,text+e::kMaxMappedBytes,8);Refuse(bad,e::Result::Range);
    // Fuzz a bounded program header and image header corpus. A successful
    // parse always has its executable entry in a file-backed user segment.
    U32 rand=1234567;
    for(unsigned i=0;i<2000;++i) {
        bad=b;rand=rand*1664525u+1013904223u;
        const unsigned offset=rand%(64+3*56);
        rand=rand*1664525u+1013904223u;bad[offset]^=U8((rand>>24)|1);
        e::Plan q{};
        if (e::Parse(bad.data(),bad.size(),guard,q)==e::Result::Ok) {
            assert(q.count>0 && q.count<=e::kMaxSegments);
            bool entry=false;
            for (unsigned j=0;j<q.count;++j) {
                auto s=q.segments[j];
                assert(s.address>=v::kUserFirst && e::Fits(s.address,s.mapped_bytes,guard));
                assert(!(s.protection&v::kWrite)||!(s.protection&v::kExec));
                assert(e::Fits(s.offset,s.file_bytes,bad.size()));
                if ((s.protection&v::kExec)&&q.entry>=s.address&&q.entry-s.address<s.file_bytes)entry=true;
            }
            assert(entry);
        } else assert(!q.count && !q.entry);
    }
    puts("ELF64 malformed/truncated, ELF32, unsupported formats, W^X, entry, stack guard, overlap and 2000 mutations: PASS");
}
struct Arena : v::Frames,v::Phys {
    static constexpr U64 base=0x200000;
    std::vector<U64> words=std::vector<U64>(128*512,~U64(0));
    std::vector<U64> available;
    U64 next=base;
    unsigned used=0,calls=0;
    unsigned fail_after=~0u;
    U64 Alloc() override {
        if (calls++ >= fail_after) return 0;
        U64 pa=0;
        if(!available.empty()){pa=available.back();available.pop_back();}
        else if((next-base)/4096<128){pa=next;next+=4096;}
        if(pa)++used;
        return pa;
    }
    void Free(U64 p) override {assert(used);--used;available.push_back(p);}
    U64* Table(U64 p) override {assert(p>=base&&(p-base)%4096==0&&(p-base)/4096<128);return &words[(p-base)/8];}
};
static U8 Byte(Arena& a,v::Space& s,U64 va) {
    auto w=s.Query(va);assert(w.present);
    return reinterpret_cast<U8*>(a.Table(w.pa&~U64(4095)))[w.pa&4095];
}
static void Install() {
    auto b=Image(); Arena a; v::Features feat{};feat.nx=true;
    v::Space k(a,a,feat),u(a,a,feat),other(a,a,feat);
    assert(k.Create()==v::Error::Ok&&u.Create()==v::Error::Ok&&other.Create()==v::Error::Ok);
    assert(k.MapFresh(v::kKernelBase,4096,v::kRead|v::kWrite)==v::Error::Ok);
    assert(u.ShareKernelHalf(k)==v::Error::Ok&&other.ShareKernelHalf(k)==v::Error::Ok);
    U64 entry=99,other_entry=99;
    assert(e::Install(b.data(),b.size(),guard,u,a,entry)==e::Result::Ok&&entry==text+4);
    assert(e::Install(b.data(),b.size(),guard,other,a,other_entry)==e::Result::Ok);
    auto rx=u.Query(text),rw=u.Query(data);
    assert(rx.present&&rx.user&&rx.exec&&!rx.write&&rx.owned);
    assert(rw.present&&rw.user&&!rw.exec&&rw.write&&rw.owned);
    assert(u.Query(v::kKernelBase).present&&!u.Query(v::kKernelBase).user);
    assert(rx.pa!=other.Query(text).pa&&rw.pa!=other.Query(data).pa);
    assert(!u.Query(guard).present&&!u.Query(text+4096).present);
    for(unsigned i=0;i<32;++i)assert(Byte(a,u,text+i)==0x40+i);
    for(unsigned i=32;i<4096;++i)assert(!Byte(a,u,text+i));
    for(unsigned i=0;i<16;++i)assert(Byte(a,u,data+i)==0xa0+i);
    for(unsigned i=16;i<8192;++i)assert(!Byte(a,u,data+i));
    reinterpret_cast<U8*>(a.Table(rw.pa))[0]=7;
    assert(Byte(a,other,data)==0xa0);
    u.Destroy();other.Destroy();k.Destroy();assert(a.used==0);

    // Rejected image leaves the supplied address space untouched.
    v::Space bad(a,a,feat);assert(bad.Create()==v::Error::Ok);
    const auto initial=a.used;
    auto wrong=b;wrong[4]=1;
    assert(e::Install(wrong.data(),wrong.size(),guard,bad,a,entry)==e::Result::WrongClass);
    assert(!entry&&a.used==initial&&!bad.Query(text).present);
    // Failure on the second segment rolls back the first and preserves
    // pre-existing mapping at the conflicting destination.
    assert(bad.MapFresh(data,4096,v::kRead|v::kWrite|v::kUser)==v::Error::Ok);
    const auto preserved=bad.Query(data).pa;
    assert(e::Install(b.data(),b.size(),guard,bad,a,entry)==e::Result::Mapping);
    assert(!entry&&!bad.Query(text).present&&bad.Query(data).pa==preserved);
    bad.Destroy();assert(a.used==0);

    // Allocation pressure after the first page: no partial program can run.
    v::Space exhausted(a,a,feat);assert(exhausted.Create()==v::Error::Ok);
    a.fail_after=a.calls+5;
    assert(e::Install(b.data(),b.size(),guard,exhausted,a,entry)==e::Result::Mapping);
    assert(!entry&&!exhausted.Query(text).present&&!exhausted.Query(data).present);
    exhausted.Destroy();assert(a.used==0);
    puts("Real vm64 mappings: RX/RW-NX, private frames, BSS/padding, rollback and no leaks: PASS");
}
int main(){Validate();Install();puts("ELF64 loader: all tests passed");}
