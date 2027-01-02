#include <drivers/gpu/native_dma.hpp>
#include <cassert>
#include <cstdio>
using namespace kos::drivers::gpu::native_dma;

struct Fake final : Adapter {
    struct Entry { uint64_t token; Owner owner; bool pinned, mapped; BusSpan bus; uint64_t incarnation; };
    Entry entries[64]{};
    uint64_t next = 0, retired[32]{};
    unsigned nr = 0, pins = 0, maps = 0, removes = 0, unpins = 0, syncs = 0, retires = 0;
    Domain domain{true, true, true, 0xffffffffull, 1};
    uint64_t alternate_incarnation=0, alternate_owner=0, last_removed=0;
    bool switch_on_pin=false, switch_on_map=false, switch_on_sync=false;
    void Replace(Owner o) {
        const auto old=CheckDomain(o).incarnation;
        assert(old && old!=~uint64_t(0));
        alternate_owner=o.lifetime; alternate_incarnation=old+1;
    }
    bool fail_pin=false, fail_map=false, fail_remove=false, fail_sync=false, fail_retire=false;
    uint64_t fail_retire_owner=0, forced_bus=0, forced_physical=0, forced_token=0;
    bool missing_token=false, bad_physical_size=false;
    bool bad_physical=false, bad_bus=false, high_physical=false, high_bus=false;
    bool IsRetired(Owner o) const {
        for (unsigned i=0;i<nr;++i) if (retired[i]==o.lifetime) return true;
        return false;
    }
    Domain CheckDomain(Owner o) override {
        if (IsRetired(o)) return {};
        auto d=domain;
        if (alternate_owner==o.lifetime) d.incarnation=alternate_incarnation;
        return d;
    }
    bool PinZeroed(Owner o,uint32_t bytes,PinnedRam& p) override {
        if(fail_pin)return false;
        assert(next<64 && !IsRetired(o)); ++pins;
        Entry& e=entries[next]; e={++next,o,true,false,{},0};
        p={e.token,{high_physical?0x100000000ull:bad_physical?0x1001ull:
            0x100000ull+e.token*MaxBuffer,bytes}};
        if(forced_physical) p.physical.base=forced_physical;
        if(forced_token) p.token=forced_token;
        if(missing_token) p.token=0;
        if(bad_physical_size) p.physical.bytes-=1;
        if(switch_on_pin) Replace(o);
        return true;
    }
    Entry& Get(Owner o,const PinnedRam& p) {
        assert(p.token && p.token<=next);
        auto& e=entries[p.token-1];
        assert(e.pinned && e.owner.lifetime==o.lifetime);
        return e;
    }
    bool Map(Owner o,uint64_t incarnation,const PinnedRam& p,Access a,BusSpan& out) override {
        auto& e=Get(o,p); assert(!e.mapped && ValidAccess(a));
        assert(incarnation && incarnation==CheckDomain(o).incarnation);
        if(fail_map)return false;
        ++maps; e.mapped=true; e.incarnation=incarnation;
        e.bus={forced_bus?forced_bus:high_bus?0x100000000ull:bad_bus?0xfffff001ull:
            0x80000000ull+p.token*MaxBuffer,p.physical.bytes};
        out=e.bus;
        if(switch_on_map) Replace(o);
        return true;
    }
    bool Synchronize(Owner o,uint64_t incarnation,const PinnedRam& p,Access,Sync,uint32_t off,uint32_t bytes) override {
        auto& e=Get(o,p); assert(e.mapped && bytes && off+bytes<=p.physical.bytes);
        assert(incarnation==e.incarnation && incarnation==CheckDomain(o).incarnation);
        ++syncs;
        if(switch_on_sync) Replace(o);
        return !fail_sync;
    }
    bool Remove(Owner o,uint64_t incarnation,const PinnedRam& p,const BusSpan& b) override {
        auto& e=Get(o,p);assert(e.mapped&&b.base==e.bus.base&&b.bytes==e.bus.bytes);
        assert(incarnation && incarnation==e.incarnation);
        last_removed=incarnation;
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
        f.domain.incarnation=0;
        assert(broker.Allocate(a,1,rw,h)==Result::NoIsolation && !f.pins);
        f.domain.incarnation=1;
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
    // Domain replacement with unchanged readiness and bus width is not proof
    // of continuity; no old handle or synchronization may reach the new domain.
    {
        Fake f; Broker broker(f);
        Handle peer{}, other{};
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        assert(broker.Allocate(a,1,rw,peer)==Result::Ok);
        assert(broker.Allocate(b,1,rw,other)==Result::Ok);
        f.Replace(a);
        assert(broker.Allocate(a,1,rw,k)==Result::Quarantined && !k.value && f.pins==3);
        assert(broker.BusForKernel(a,h,span)==Result::Quarantined&&!span.base);
        assert(broker.Synchronize(a,peer,Sync::ForDevice,0,1)==Result::Quarantined&&!f.syncs);
        assert(broker.BusForKernel(b,other,span)==Result::Ok);
        f.fail_remove=true;
        assert(broker.Release(a,h)==Result::Quarantined && f.last_removed==1 && !f.unpins);
        f.fail_remove=false;
        assert(broker.RevokeOwner(a)==Result::Ok && f.last_removed==1 && f.unpins==2);
        assert(broker.Allocate(a,1,rw,k)==Result::NoIsolation); // cannot reuse lifetime
        assert(broker.Release(b,other)==Result::Ok && !broker.TotalCharged());
    }
    {
        Fake f; Broker broker(f);
        f.switch_on_pin=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Quarantined);
        assert(!f.maps&&!h.value&&f.unpins==1&&!broker.TotalCharged());
    }
    {
        Fake f; Broker broker(f);
        f.switch_on_map=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Quarantined);
        assert(f.maps==1&&!h.value&&!f.unpins&&broker.Charged(a)==PageSize);
        assert(broker.Allocate(a,1,rw,k)==Result::Quarantined&&!k.value);
        assert(broker.RevokeOwner(a)==Result::Ok && f.last_removed==1 && f.unpins==1);
    }
    {
        Fake f; Broker broker(f);
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        assert(broker.Allocate(a,1,rw,k)==Result::Ok);
        f.switch_on_sync=true;
        assert(broker.Synchronize(a,h,Sync::ForDevice,0,1)==Result::Quarantined);
        assert(broker.BusForKernel(a,k,span)==Result::Quarantined&&!span.base);
        assert(broker.Synchronize(a,k,Sync::ForCpu,0,1)==Result::Quarantined&&f.syncs==1);
        assert(broker.RevokeOwner(a)==Result::Ok&&f.unpins==2&&f.last_removed==1);
    }
    {
        Fake f; Broker broker(f);
        f.domain.bus_limit=0x1ffffffffull; f.high_bus=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        f.domain.bus_limit=0xffffffffull; f.high_bus=false;
        assert(broker.Allocate(a,1,rw,k)==Result::Quarantined&&!k.value);
        assert(broker.BusForKernel(a,h,span)==Result::Quarantined);
        assert(broker.RevokeOwner(a)==Result::Ok && !broker.TotalCharged());
    }
    // Two mappings in one translation context cannot occupy overlapping
    // whole pages, even if neither logical payload reaches the overlap.
    {
        Fake f; Broker broker(f);
        Handle adjacent{}, other{};
        f.forced_bus=0x80000000;
        assert(broker.Allocate(a,PageSize+1,rw,h)==Result::Ok);
        f.forced_bus=0x80002000;
        assert(broker.Allocate(a,1,rw,adjacent)==Result::Ok); // adjacent is valid
        f.forced_bus=0x80001000;
        assert(broker.Allocate(b,1,rw,other)==Result::Ok); // independent IOVA
        assert(broker.Allocate(a,1,rw,k)==Result::Quarantined&&!k.value);
        assert(f.maps==4 && !f.removes && !f.unpins);
        assert(broker.Charged(a)==4*PageSize && broker.Charged(b)==PageSize);
        assert(broker.BusForKernel(a,h,span)==Result::Quarantined&&!span.base);
        assert(broker.Synchronize(a,adjacent,Sync::ForDevice,0,1)==Result::Quarantined);
        assert(!f.syncs);
        assert(broker.Release(a,h)==Result::Quarantined&&!f.removes&&!f.unpins);
        assert(broker.Release(a,adjacent)==Result::Quarantined&&!f.removes&&!f.unpins);
        assert(broker.Allocate(a,1,rw,k)==Result::Quarantined&&f.pins==4);
        assert(broker.BusForKernel(b,other,span)==Result::Ok&&span.base==0x80001000);
        f.fail_retire=true;
        assert(broker.RevokeOwner(a)==Result::Quarantined&&!f.removes&&!f.unpins);
        assert(broker.Release(a,h)==Result::Quarantined&&!f.removes);
        f.fail_retire=false;f.fail_remove=true;
        assert(broker.RevokeOwner(a)==Result::Quarantined&&f.removes==3&&!f.unpins);
        assert(broker.Charged(a)==4*PageSize);
        f.fail_remove=false;
        assert(broker.RevokeOwner(a)==Result::Ok&&f.unpins==3&&!broker.Charged(a));
        assert(broker.Allocate(a,1,rw,k)==Result::NoIsolation);
        assert(broker.Release(b,other)==Result::Ok&&!broker.TotalCharged());
    }
    // Inclusive high address and exact duplicate, without wraparound.
    {
        Fake f; Broker broker(f);
        f.domain.bus_limit=~uint64_t(0);
        f.forced_bus=0xffffffffffffe000ull;
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        f.forced_bus=0xfffffffffffff000ull;
        assert(broker.Allocate(a,1,rw,k)==Result::Ok);
        Handle denied{};
        assert(broker.Allocate(a,1,rw,denied)==Result::Quarantined&&!denied.value&&!f.unpins);
        assert(broker.RevokeAll()==Result::Ok&&f.unpins==3&&!broker.TotalCharged());
    }
    // A malformed successful map with older mappings is ambiguous, not
    // safely removable on its own. A different owner remains usable.
    {
        Fake f; Broker broker(f);
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        assert(broker.Allocate(b,1,rw,k)==Result::Ok);
        f.bad_bus=true;
        Handle denied{};
        assert(broker.Allocate(a,1,rw,denied)==Result::Quarantined&&!denied.value);
        assert(broker.Release(a,h)==Result::Quarantined&&!f.removes&&!f.unpins);
        assert(broker.BusForKernel(b,k,span)==Result::Ok);
        assert(broker.RevokeOwner(a)==Result::Ok&&f.unpins==2);
        assert(broker.Release(b,k)==Result::Ok&&!broker.TotalCharged());
    }
    // Same address can be reused after a proven normal removal.
    {
        Fake f; Broker broker(f);f.forced_bus=0x80000000;
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        assert(broker.Release(a,h)==Result::Ok);
        assert(broker.Allocate(a,1,rw,k)==Result::Ok&&h.value!=k.value);
        assert(broker.Release(a,k)==Result::Ok);
    }
    // Even translated IOVAs in independent domains cannot share backing RAM.
    // Once ownership is ambiguous, retirement alone cannot prove which
    // successful pin may be scrubbed; the broker retains all outstanding pins.
    for(unsigned scenario=0;scenario<7;++scenario) {
        Fake f; Broker broker(f);
        constexpr uint64_t base=0x200000ull;
        f.forced_physical=base;
        assert(broker.Allocate(a,PageSize+1,rw,h)==Result::Ok);
        f.forced_physical=base+2*PageSize;
        assert(broker.Allocate(b,1,rw,k)==Result::Ok); // adjacent, not aliased
        if(scenario==0)f.forced_physical=base+PageSize; // partial rounded overlap
        if(scenario==1)f.forced_physical=base; // exact base, another domain
        if(scenario==2){f.forced_physical=base+3*PageSize;f.forced_token=1;}
        if(scenario==3){f.forced_physical=base+3*PageSize;f.missing_token=true;}
        if(scenario==4)f.forced_physical=base+1; // malformed physical span
        if(scenario==5){f.forced_physical=base+3*PageSize;f.bad_physical_size=true;}
        if(scenario==6){f.forced_physical=base;f.switch_on_pin=true;}
        Handle denied{};
        assert(broker.Allocate(scenario==0?a:c,1,rw,denied)==Result::Quarantined&&!denied.value);
        assert(f.pins==3&&f.maps==2&&!f.removes&&!f.unpins);
        assert(broker.TotalCharged()==4*PageSize);
        assert(broker.BusForKernel(a,h,span)==Result::Quarantined&&!span.base);
        assert(broker.BusForKernel(b,k,span)==Result::Quarantined&&!span.base);
        assert(broker.Synchronize(b,k,Sync::ForDevice,0,1)==Result::Quarantined&&!f.syncs);
        assert(broker.Release(a,h)==Result::Quarantined&&!f.unpins&&!f.removes);
        assert(broker.Allocate({4},1,rw,denied)==Result::Quarantined&&f.pins==3);
        f.fail_retire=true;
        assert(broker.RevokeAll()==Result::Quarantined&&!f.removes&&!f.unpins);
        f.fail_retire=false;
        assert(broker.RevokeAll()==Result::Quarantined&&!f.removes&&!f.unpins);
        assert(broker.TotalCharged()==4*PageSize);
        assert(broker.Allocate({5},1,rw,denied)==Result::Quarantined&&!denied.value&&f.pins==3);
    }
    // A prior quarantined lease still owns physical backing; no reuse until
    // the adapter has positively removed and scrubbed the original pin.
    {
        Fake f;Broker broker(f);f.forced_physical=0xfffff000ull;
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        f.fail_remove=true;
        assert(broker.Release(a,h)==Result::Quarantined&&!f.unpins);
        assert(broker.Allocate(b,1,rw,k)==Result::Quarantined&&!k.value&&f.maps==1);
        f.fail_remove=false;
        assert(broker.RevokeAll()==Result::Quarantined&&!f.unpins&&f.removes==1);
        assert(broker.TotalCharged()==2*PageSize);
    }
    {
        Fake f;Broker broker(f);f.forced_physical=0xfffff000ull;
        assert(broker.Allocate(a,1,rw,h)==Result::Ok);
        assert(broker.Release(a,h)==Result::Ok);
        assert(broker.Allocate(b,1,rw,k)==Result::Ok && k.value!=h.value);
        assert(broker.Release(b,k)==Result::Ok&&!broker.TotalCharged()&&f.unpins==2);
    }
    {
        Fake f;Broker broker(f);f.missing_token=true;
        assert(broker.Allocate(a,1,rw,h)==Result::Quarantined&&!h.value&&!f.maps);
        assert(broker.Allocate(b,1,rw,k)==Result::Quarantined&&f.pins==1);
        assert(broker.RevokeAll()==Result::Quarantined&&!f.unpins&&broker.TotalCharged()==PageSize);
    }
    std::puts("native GPU DMA contract: bounds, isolation, quotas, revocation, incarnation, bus/physical exclusivity and quarantine PASS");
}
