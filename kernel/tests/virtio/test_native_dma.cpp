#include <drivers/gpu/native_dma.hpp>
#include <cassert>
#include <cstdio>
using namespace kos::drivers::gpu::native_dma;

struct Fake final : Adapter {
    struct Entry { uint64_t token; Owner owner; bool pinned, mapped; BusSpan bus; };
    Entry entries[64]{};
    uint64_t next = 0, retired[32]{};
    unsigned nr = 0, pins = 0, maps = 0, removes = 0, unpins = 0, syncs = 0, retires = 0;
    Domain domain{true, true, true, 0xffffffffull};
    bool fail_pin=false, fail_map=false, fail_remove=false, fail_sync=false, fail_retire=false;
    uint64_t fail_retire_owner=0;
    bool bad_physical=false, bad_bus=false, high_physical=false, high_bus=false;
    bool IsRetired(Owner o) const {
        for (unsigned i=0;i<nr;++i) if (retired[i]==o.lifetime) return true;
        return false;
    }
    Domain CheckDomain(Owner o) override {
        return IsRetired(o) ? Domain{} : domain;
    }
    bool PinZeroed(Owner o,uint32_t bytes,PinnedRam& p) override {
        if(fail_pin)return false;
        assert(next<64 && !IsRetired(o)); ++pins;
        Entry& e=entries[next]; e={++next,o,true,false,{}};
        p={e.token,{high_physical?0x100000000ull:bad_physical?0x1001ull:
            0x100000ull+e.token*MaxBuffer,bytes}};
        return true;
    }
    Entry& Get(Owner o,const PinnedRam& p) {
        assert(p.token && p.token<=next);
        auto& e=entries[p.token-1];
        assert(e.pinned && e.owner.lifetime==o.lifetime);
        return e;
    }
    bool Map(Owner o,const PinnedRam& p,Access a,BusSpan& out) override {
        auto& e=Get(o,p); assert(!e.mapped && ValidAccess(a));
        if(fail_map)return false;
        ++maps; e.mapped=true;
        e.bus={high_bus?0x100000000ull:bad_bus?0xfffff001ull:
            0x80000000ull+p.token*MaxBuffer,p.physical.bytes};
        out=e.bus; return true;
    }
    bool Synchronize(Owner o,const PinnedRam& p,Access,Sync,uint32_t off,uint32_t bytes) override {
        auto& e=Get(o,p); assert(e.mapped && bytes && off+bytes<=p.physical.bytes);
        ++syncs; return !fail_sync;
    }
    bool Remove(Owner o,const PinnedRam& p,const BusSpan& b) override {
        auto& e=Get(o,p);assert(e.mapped&&b.base==e.bus.base&&b.bytes==e.bus.bytes);
        ++removes;if(fail_remove)return false;
        e.mapped=false;return true;
    }
    void ScrubAndUnpin(Owner o,const PinnedRam& p) override {
        auto& e=Get(o,p);assert(!e.mapped);e.pinned=false;++unpins;
    }
    bool RetireDomain(Owner o) override {
        ++retires;if(!IsRetired(o)){assert(nr<32);retired[nr++]=o.lifetime;}
        return !fail_retire && o.lifetime!=fail_retire_owner;
    }
};

int main() {
    constexpr Owner a{1}, b{2}, c{3};
    constexpr Access rw=Access::Bidirectional;
    Handle h{}, k{};
    BusSpan span{};
    assert(!ValidSpan(0,PageSize,0xffffffffull));
    assert(!ValidSpan(4097,PageSize,0xffffffffull));
    assert(!ValidSpan(4096,0,0xffffffffull));
    assert(!ValidSpan(4096,1,0xffffffffull));
    assert(!ValidSpan(0xfffff000ull,8192,0xffffffffull));
    assert(ValidSpan(0xfffff000ull,4096,0xffffffffull));
    assert(!ValidSpan(0xfffffffffffff000ull,8192,~uint64_t(0)));
    {
        Fake f; Broker broker(f);
        assert(broker.Allocate({},1,rw,h)==Result::Invalid);
        assert(broker.Allocate(a,0,rw,h)==Result::Invalid);
        assert(broker.Allocate(a,MaxBuffer+1,rw,h)==Result::Invalid);
        assert(broker.Allocate(a,0xffffffffu,rw,h)==Result::Invalid);
        assert(broker.Allocate(a,1,static_cast<Access>(255),h)==Result::Invalid);
        f.domain.verified=false; assert(broker.Allocate(a,1,rw,h)==Result::NoIsolation);
        f.domain.verified=true;f.domain.isolated=false;
        assert(broker.Allocate(a,1,rw,h)==Result::NoIsolation);
        f.domain.isolated=true;f.domain.bus_master_disabled=false;
        assert(broker.Allocate(a,1,rw,h)==Result::NoIsolation);
        f.domain.bus_master_disabled=true;f.domain.bus_limit=4096;
        assert(broker.Allocate(a,1,rw,h)==Result::NoIsolation);
        assert(!f.pins&&!f.maps&&!broker.TotalCharged()&&!h.value);
        f.domain.bus_limit=0xffffffffull;
        assert(broker.Allocate(a,PageSize+1,rw,h)==Result::Ok);
        assert(broker.Charged(a)==2*PageSize && broker.Charged(b)==0);
        assert(broker.BusForKernel(a,h,span)==Result::Ok&&span.bytes==PageSize+1);
        assert(span.base!=0x100000ull+MaxBuffer);
        assert(broker.BusForKernel(b,h,span)==Result::StaleOrForeign&&!span.base);
        assert(broker.Release(b,h)==Result::StaleOrForeign);
        assert(broker.Synchronize(b,h,Sync::ForDevice,0,1)==Result::StaleOrForeign);
        assert(broker.Synchronize(a,h,Sync::ForDevice,PageSize,1)==Result::Ok);
        assert(broker.Synchronize(a,h,Sync::ForCpu,0,PageSize+1)==Result::Ok);
        assert(broker.Synchronize(a,h,Sync::ForCpu,PageSize,2)==Result::Invalid);
        assert(broker.Synchronize(a,h,Sync::ForCpu,0,0)==Result::Invalid);
        assert(broker.Synchronize(a,h,Sync::ForCpu,1,0xffffffffu)==Result::Invalid);
        assert(broker.Synchronize(a,h,static_cast<Sync>(3),0,1)==Result::Invalid);
        assert(f.syncs==2 && !f.removes);
        assert(broker.Release(a,h)==Result::Ok&&!broker.TotalCharged());
        assert(broker.Allocate(a,1,Access::DeviceRead,k)==Result::Ok && k.value!=h.value);
        assert(broker.Release(a,h)==Result::StaleOrForeign);
        assert(broker.Release(a,k)==Result::Ok && f.unpins==2);
    }
    {
        Fake f; Broker broker(f);
        f.fail_pin=true; assert(broker.Allocate(a,1,rw,h)==Result::PinFailed);
        f.fail_pin=false; f.bad_physical=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Address && !f.maps && f.unpins==1);
        f.bad_physical=false; f.high_physical=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Address && !f.maps && f.unpins==2);
        f.high_physical=false; f.fail_map=true;
        assert(broker.Allocate(a,1,rw,h)==Result::MapFailed && f.unpins==3);
        f.fail_map=false;f.bad_bus=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Address && f.removes==1 && f.unpins==4);
        f.bad_bus=false;f.high_bus=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Address && f.removes==2 && f.unpins==5);
        assert(!h.value && !broker.TotalCharged());
        f.domain.bus_limit=0x1ffffffffull;
        assert(broker.Allocate(a,1,Access::DeviceWrite,h)==Result::Ok);
        assert(broker.BusForKernel(a,h,span)==Result::Ok && span.base==0x100000000ull);
        assert(broker.Release(a,h)==Result::Ok && f.unpins==6);
    }
    {
        Fake f; Broker broker(f);
        for(unsigned n=0;n<4;++n)assert(broker.Allocate(a,MaxBuffer,rw,h)==Result::Ok);
        assert(broker.Charged(a)==OwnerQuota && broker.TotalCharged()==OwnerQuota);
        assert(broker.Allocate(a,1,rw,h)==Result::Quota && f.pins==4);
        assert(broker.Allocate(b,MaxBuffer,rw,k)==Result::Ok);
        f.fail_retire_owner=a.lifetime;
        assert(broker.RevokeAll()==Result::Quarantined && f.unpins==1);
        assert(broker.Charged(a)==OwnerQuota && broker.Charged(b)==0);
        f.fail_retire_owner=0;
        assert(broker.RevokeAll()==Result::Ok && f.unpins==5);
    }
    {
        Fake f; Broker broker(f);
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        f.domain.isolated=false;
        assert(broker.BusForKernel(a,h,span)==Result::Quarantined&&!span.base);
        assert(broker.Synchronize(a,h,Sync::ForDevice,0,1)==Result::Quarantined);
        assert(!f.syncs);
        f.domain.isolated=true;
        assert(broker.Allocate(a,1,rw,k)==Result::Quarantined);
        assert(broker.RevokeOwner(a)==Result::Ok && !broker.TotalCharged());
    }
    {
        Fake f; Broker broker(f);
        for(unsigned owner=1;owner<=4;++owner)
            for(unsigned n=0;n<4;++n)assert(broker.Allocate({owner},MaxBuffer,rw,h)==Result::Ok);
        assert(broker.TotalCharged()==GlobalQuota);
        assert(broker.Allocate(a,1,rw,h)==Result::Quota);
        assert(broker.Allocate({5},1,rw,h)==Result::Quota);
        assert(f.pins==16 && f.maps==16);
        assert(broker.RevokeAll()==Result::Ok && !broker.TotalCharged());
        assert(f.retires==4 && f.removes==16 && f.unpins==16);
        assert(broker.Allocate(a,1,rw,h)==Result::NoIsolation);
        assert(broker.Allocate({5},1,rw,h)==Result::Ok);
        assert(broker.Release({5},h)==Result::Ok);
    }
    {
        Fake f; Broker broker(f);
        for(unsigned i=0;i<MaxLeases;++i)assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        assert(broker.Allocate(b,1,rw,k)==Result::Busy);
        assert(broker.RevokeOwner(a)==Result::Ok && !broker.TotalCharged());
    }
    {
        Fake f; Broker broker(f);
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        assert(broker.Allocate(b,1,rw,k)==Result::Ok);
        f.fail_remove=true;
        assert(broker.Release(a,h)==Result::Quarantined && !f.unpins);
        assert(broker.BusForKernel(a,h,span)==Result::Quarantined && !span.base);
        assert(broker.Allocate(a,1,rw,h)==Result::Quarantined);
        assert(broker.Charged(a)==PageSize);
        assert(broker.BusForKernel(b,k,span)==Result::Ok);
        f.fail_remove=false;f.fail_retire=true;
        assert(broker.RevokeAll()==Result::Quarantined && f.unpins==0);
        assert(broker.TotalCharged()==2*PageSize);
        assert(broker.BusForKernel(b,k,span)==Result::Quarantined);
        f.fail_retire=false;
        assert(broker.RevokeAll()==Result::Ok && f.unpins==2 && !broker.TotalCharged());
        assert(broker.Allocate(a,1,rw,h)==Result::NoIsolation);
        assert(broker.Allocate(c,1,rw,h)==Result::Ok);
        assert(broker.Release(c,h)==Result::Ok);
    }
    {
        Fake f; Broker broker(f);
        f.bad_bus=true;f.fail_remove=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Quarantined && !h.value);
        assert(broker.TotalCharged()==PageSize && f.unpins==0);
        f.fail_remove=false;
        assert(broker.RevokeOwner(a)==Result::Ok&&!broker.TotalCharged()&&f.unpins==1);
        f.bad_bus=false;
        assert(broker.Allocate(b,1,rw,k)==Result::Ok);
        f.fail_sync=true;
        assert(broker.Synchronize(b,k,Sync::ForDevice,0,1)==Result::SyncFailed);
        assert(broker.BusForKernel(b,k,span)==Result::Quarantined);
        assert(broker.Release(b,k)==Result::Ok&&f.unpins==2);
    }
    std::puts("native GPU DMA contract: bounds, isolation, quotas, revocation and quarantine PASS");
}
