// Host-only composition of the native DMA and queue contracts (#309).
// This is not a TU116 driver, GSP RPC, IOMMU or bus-master implementation.
#include <drivers/gpu/native_queue.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

namespace dma = kos::drivers::gpu::native_dma;
namespace nq = kos::drivers::gpu::native_queue;
using namespace kos::common;

struct Lab final : dma::Adapter, nq::Authority, nq::Backend {
    struct Buffer {
        dma::Owner owner{};
        dma::Handle handle{};
        dma::Access access{};
        uint32_t logical=0;
        bool mapped=false,pinned=false;
        uint64_t incarnation=0;
        unsigned char cpu[dma::PageSize]{},device[dma::PageSize]{};
    };
    Buffer buffers[4]{};
    dma::Broker broker{*this};
    unsigned allocated=0;
    bool closed[3]{},isolated=true,complete=false,lost=false,stop=false;
    uint64_t serial=0, retained_incarnation=0, forced_bus=0, forced_physical=0;
    uint64_t incarnations[3]{0,1,1};
    nq::Retained permit{};
    dma::Owner retained_owner{};
    nq::Fence active{};
    nq::Batch recipe{};
    unsigned syncs=0,unpins=0,writes=0;

    static bool Same(dma::Owner a,dma::Owner b) {return a.lifetime==b.lifetime;}
    dma::Domain CheckDomain(dma::Owner o) override {
        if(!o.lifetime || o.lifetime>=3 || closed[o.lifetime])return {};
        return {true, isolated, true,0xffffffffull,incarnations[o.lifetime]};
    }
    Buffer& Pin(dma::Owner o,const dma::PinnedRam& p) {
        assert(p.token && p.token<=allocated);
        auto& b=buffers[p.token-1];assert(b.pinned&&Same(o,b.owner));return b;
    }
    bool PinZeroed(dma::Owner o,uint32_t n,dma::PinnedRam& p) override {
        if(allocated==4 || n!=dma::PageSize)return false;
        auto& b=buffers[allocated];b={};b.owner=o;b.pinned=true;
        p={++allocated,{forced_physical?forced_physical:0x100000ull+allocated*dma::PageSize,n}};return true;
    }
    bool Map(dma::Owner o,uint64_t incarnation,const dma::PinnedRam& p,dma::Access a,dma::BusSpan& out) override {
        auto& b=Pin(o,p);assert(incarnation==CheckDomain(o).incarnation && incarnation);
        b.access=a;b.mapped=true;b.incarnation=incarnation;
        out={forced_bus?forced_bus:0x80000000ull+p.token*dma::PageSize,p.physical.bytes};return true;
    }
    bool Synchronize(dma::Owner o,uint64_t incarnation,const dma::PinnedRam& p,dma::Access,dma::Sync dir,
                     uint32_t off,uint32_t n) override {
        auto& b=Pin(o,p);assert(b.mapped&&n<=dma::PageSize-off);
        assert(incarnation==b.incarnation&&incarnation==CheckDomain(o).incarnation);
        if(dir==dma::Sync::ForDevice)std::memcpy(b.device+off,b.cpu+off,n);
        else std::memcpy(b.cpu+off,b.device+off,n);
        ++syncs;return true;
    }
    bool Remove(dma::Owner o,uint64_t incarnation,const dma::PinnedRam& p,const dma::BusSpan&) override {
        auto& b=Pin(o,p);assert(incarnation==b.incarnation);
        if(permit.token && Same(o,retained_owner))return false;
        assert(b.mapped);b.mapped=false;return true;
    }
    void ScrubAndUnpin(dma::Owner o,const dma::PinnedRam& p) override {
        auto& b=Pin(o,p);assert(!b.mapped);
        std::memset(b.cpu,0,sizeof b.cpu);std::memset(b.device,0,sizeof b.device);
        b.pinned=false;++unpins;
    }
    bool RetireDomain(dma::Owner o) override {
        closed[o.lifetime]=true;return !permit.token || !Same(o,retained_owner);
    }
    dma::Handle Allocate(dma::Owner o,uint32_t n,dma::Access a) {
        dma::Handle h{};assert(broker.Allocate(o,n,a,h)==dma::Result::Ok);
        buffers[allocated-1].handle=h;buffers[allocated-1].logical=n;return h;
    }
    Buffer* Find(dma::Owner o,dma::Handle h) {
        for(auto& b:buffers)if(b.pinned&&b.mapped&&Same(o,b.owner)&&
            h.value&&h.value==b.handle.value)return &b;
        return nullptr;
    }
    bool Check(dma::Owner o,dma::Handle h,uint32_t off,uint32_t n,bool read) {
        auto* b=Find(o,h);
        if(!b||off>=b->logical||!n||n>b->logical-off||
           (read?b->access==dma::Access::DeviceWrite:b->access==dma::Access::DeviceRead))return false;
        dma::BusSpan span{};
        return broker.BusForKernel(o,h,span)==dma::Result::Ok&&span.bytes==b->logical;
    }
    bool Acquire(dma::Owner o,const nq::Batch& b,nq::Retained& out) override {
        out={};
        if(!o.lifetime||o.lifetime>=3||closed[o.lifetime]||permit.token||
           !isolated||!nq::ValidBatch(b)||b.count!=1)return false;
        const auto& c=b.commands[0];
        if(!Check(o,c.destination,c.destination_offset,c.bytes,false)||
           (c.operation==nq::Operation::Copy&&
            !Check(o,c.source,c.source_offset,c.bytes,true)))return false;
        if(c.operation==nq::Operation::Copy&&broker.Synchronize(o,c.source,
            dma::Sync::ForDevice,c.source_offset,c.bytes)!=dma::Result::Ok)return false;
        if(broker.Synchronize(o,c.destination,dma::Sync::ForDevice,
            c.destination_offset,c.bytes)!=dma::Result::Ok)return false;
        recipe=b;retained_owner=o;retained_incarnation=CheckDomain(o).incarnation;
        permit={++serial};out=permit;return true;
    }
    bool Valid(dma::Owner o,nq::Retained r) override {
        if(!r.token || r.token!=permit.token || !Same(o,retained_owner))return false;
        const auto d=CheckDomain(o);
        const auto& c=recipe.commands[0];
        // Rechecking the actual leases also quarantines them on domain change.
        if(!Check(o,c.destination,c.destination_offset,c.bytes,false) ||
           (c.operation==nq::Operation::Copy &&
            !Check(o,c.source,c.source_offset,c.bytes,true)))return false;
        return d.verified&&d.isolated&&d.bus_master_disabled&&
            d.incarnation&&d.incarnation==retained_incarnation;
    }
    void Release(dma::Owner o,nq::Retained r) override {
        assert(Same(o,retained_owner)&&r.token==permit.token&&!active.value);
        permit={};recipe={};retained_owner={};retained_incarnation=0;
    }
    void CloseOwner(dma::Owner o) override {closed[o.lifetime]=true;}
    nq::Submission Submit(dma::Owner o,nq::Fence f,const nq::Batch& b,nq::Retained r) override {
        assert(Valid(o,r)&&!active.value&&b.count==1&&nq::ValidBatch(b));
        active=f;return nq::Submission::Accepted;
    }
    nq::Event Poll() override {
        if(lost){lost=false;return {nq::EventKind::DeviceLost,{}};}
        if(!complete||!active.value)return {nq::EventKind::None,{}};
        complete=false;
        auto& c=recipe.commands[0];auto* dst=Find(retained_owner,c.destination);
        assert(dst);
        if(c.operation==nq::Operation::Copy){
            auto* src=Find(retained_owner,c.source);assert(src);
            std::memcpy(dst->device+c.destination_offset,src->device+c.source_offset,c.bytes);
        }else std::memset(dst->device+c.destination_offset,0,c.bytes);
        ++writes;
        const auto synced=broker.Synchronize(retained_owner,c.destination,dma::Sync::ForCpu,
            c.destination_offset,c.bytes);
        // No success fence until host visibility is established.
        auto f=active;active={};
        return {synced==dma::Result::Ok?nq::EventKind::Complete:nq::EventKind::Failed,f};
    }
    nq::Stop Abort(nq::Fence f) override {
        assert(f.value==active.value);
        if(!stop)return nq::Stop::Pending;
        active={};complete=false;return nq::Stop::Stopped;
    }
    nq::Stop Reset() override {
        if(!stop)return nq::Stop::Pending;
        active={};complete=false;return nq::Stop::Stopped;
    }
};

static nq::Batch Copy(dma::Handle src,dma::Handle dst,uint32_t n=64) {
    nq::Batch b{};b.count=1;b.commands[0]={nq::Operation::Copy,src,dst,7,13,n};return b;
}
static constexpr dma::Owner a{1},b{2};
int main(){
    {
        Lab lab;nq::Queue q(lab,lab);
        auto src=lab.Allocate(a,100,dma::Access::DeviceRead);
        auto dst=lab.Allocate(a,100,dma::Access::DeviceWrite);
        auto foreign=lab.Allocate(b,100,dma::Access::DeviceWrite);
        auto& s=*lab.Find(a,src);auto& d=*lab.Find(a,dst);auto& other=*lab.Find(b,foreign);
        for(unsigned i=0;i<dma::PageSize;++i){
            s.cpu[i]=static_cast<unsigned char>(i*31+5);
            d.cpu[i]=d.device[i]=0xA5;other.cpu[i]=other.device[i]=0x6B;
        }
        nq::Fence f{};nq::State state{};
        assert(q.Enqueue(a,Copy(src,foreign),0,100,f)==nq::Result::Denied);
        assert(q.Enqueue(a,Copy(dst,src),0,100,f)==nq::Result::Denied);
        assert(q.Enqueue(a,Copy(src,dst,94),0,100,f)==nq::Result::Denied);
        assert(!lab.syncs&&!lab.writes);
        assert(q.Enqueue(a,Copy(src,dst),0,100,f)==nq::Result::Ok);
        assert(q.Tick(1)==nq::Result::Ok&&q.Inspect(a,f)==nq::State::Running);
        assert(q.Inspect(b,f)==nq::State::Unknown&&q.Cancel(b,f,1)==nq::Result::Unknown);
        assert(q.Take(a,f,state)==nq::Result::Pending&&d.cpu[13]==0xA5);
        lab.complete=true;
        assert(q.Tick(2)==nq::Result::Ok&&q.Take(a,f,state)==nq::Result::Ok&&state==nq::State::Complete);
        for(unsigned i=0;i<dma::PageSize;++i){
            const auto expected=i>=13&&i<77?s.cpu[i-6]:0xA5;
            assert(d.cpu[i]==expected&&d.device[i]==expected);
            assert(other.cpu[i]==0x6B&&other.device[i]==0x6B);
        }
        auto clear=Copy({},dst);clear.commands[0].operation=nq::Operation::Clear;clear.commands[0].source_offset=0;
        assert(q.Enqueue(a,clear,2,100,f)==nq::Result::Ok);
        assert(q.Tick(3)==nq::Result::Ok);lab.complete=true;
        assert(q.Tick(4)==nq::Result::Ok&&q.Take(a,f,state)==nq::Result::Ok&&state==nq::State::Complete);
        for(unsigned i=0;i<dma::PageSize;++i){
            const auto expected=i>=13&&i<77?0:0xA5;
            assert(d.cpu[i]==expected&&d.device[i]==expected);
        }
        assert(lab.writes==2&&lab.syncs==5);
        assert(lab.broker.Release(a,src)==dma::Result::Ok&&lab.broker.Release(a,dst)==dma::Result::Ok);
        assert(lab.broker.Release(b,foreign)==dma::Result::Ok&&lab.broker.TotalCharged()==0&&lab.unpins==3);
        assert(q.Enqueue(a,Copy(src,dst),4,100,f)==nq::Result::Denied);
        std::puts("PASS exact copy/clear, untouched guards, ownership, permissions, bounds and stale handles");
    }
    {
        Lab lab;nq::Queue q(lab,lab);
        auto src=lab.Allocate(a,100,dma::Access::DeviceRead),dst=lab.Allocate(a,100,dma::Access::DeviceWrite);
        nq::Fence f{};nq::State state{};
        assert(q.Enqueue(a,Copy(src,dst),0,10,f)==nq::Result::Ok&&q.Tick(1)==nq::Result::Ok);
        assert(q.Tick(10)==nq::Result::Ok&&q.Inspect(a,f)==nq::State::Aborting);
        assert(lab.broker.Release(a,dst)==dma::Result::Quarantined&&lab.unpins==0);
        assert(q.Tick(1010)==nq::Result::Lost&&q.Inspect(a,f)==nq::State::Quarantined);
        assert(q.Recover()==nq::Result::Pending&&lab.permit.token&&lab.broker.TotalCharged()==2*dma::PageSize);
        assert(q.Take(a,f,state)==nq::Result::Pending);
        lab.stop=true;
        assert(q.Recover()==nq::Result::Ok&&q.Take(a,f,state)==nq::Result::Ok&&state==nq::State::DeviceLost);
        assert(lab.broker.RevokeOwner(a)==dma::Result::Ok&&lab.unpins==2&&!lab.broker.TotalCharged()&&!lab.writes);
        std::puts("PASS timeout/quarantine retains memory until positive reset");
    }
    {
        Lab lab;nq::Queue q(lab,lab);
        auto src=lab.Allocate(a,100,dma::Access::DeviceRead),dst=lab.Allocate(a,100,dma::Access::DeviceWrite);
        nq::Fence f{};nq::State state{};
        lab.isolated=false;assert(q.Enqueue(a,Copy(src,dst),0,10,f)==nq::Result::Denied);
        lab.isolated=true;assert(q.Enqueue(a,Copy(src,dst),0,10,f)==nq::Result::Ok&&q.Tick(1)==nq::Result::Ok);
        lab.lost=true;assert(q.Tick(2)==nq::Result::Lost&&q.Inspect(a,f)==nq::State::Quarantined);
        assert(q.CloseOwner(a,3)==nq::Result::Ok);
        assert(lab.broker.RevokeOwner(a)==dma::Result::Quarantined&&!lab.unpins);
        lab.stop=true;assert(q.Recover()==nq::Result::Ok&&q.Inspect(a,f)==nq::State::Unknown);
        assert(lab.broker.RevokeOwner(a)==dma::Result::Ok&&lab.unpins==2&&!lab.broker.TotalCharged());
        assert(q.Take(a,f,state)==nq::Result::Unknown&&q.Enqueue(a,Copy(src,dst),3,10,f)==nq::Result::Denied);
        dma::Handle fresh{};
        assert(lab.broker.Allocate(a,100,dma::Access::DeviceRead,fresh)==dma::Result::NoIsolation&&!fresh.value);
        std::puts("PASS isolation denial, device loss, owner exit and deferred cleanup");
    }
    {
        // Rebinding a requester after enqueue must not submit the old recipe.
        Lab lab;nq::Queue q(lab,lab);
        auto src=lab.Allocate(a,100,dma::Access::DeviceRead),dst=lab.Allocate(a,100,dma::Access::DeviceWrite);
        nq::Fence f{};nq::State state{};
        assert(q.Enqueue(a,Copy(src,dst),0,100,f)==nq::Result::Ok);
        ++lab.incarnations[a.lifetime]; // same owner, domain address limit and readiness
        assert(q.Tick(1)==nq::Result::Ok&&q.Take(a,f,state)==nq::Result::Ok&&state==nq::State::Failed);
        assert(!lab.active.value&&!lab.writes&&!lab.permit.token);
        assert(q.Enqueue(a,Copy(src,dst),1,100,f)==nq::Result::Denied);
        assert(lab.broker.RevokeOwner(a)==dma::Result::Ok&&lab.unpins==2);
    }
    {
        // An in-flight job holds its old generation until positive stop.
        Lab lab;nq::Queue q(lab,lab);
        auto src=lab.Allocate(a,100,dma::Access::DeviceRead),dst=lab.Allocate(a,100,dma::Access::DeviceWrite);
        nq::Fence f{};nq::State state{};dma::BusSpan span{};
        assert(q.Enqueue(a,Copy(src,dst),0,100,f)==nq::Result::Ok&&q.Tick(1)==nq::Result::Ok);
        ++lab.incarnations[a.lifetime];
        assert(q.Tick(2)==nq::Result::Ok&&q.Inspect(a,f)==nq::State::Aborting);
        assert(lab.broker.BusForKernel(a,dst,span)==dma::Result::Quarantined&&!span.base);
        assert(lab.broker.RevokeOwner(a)==dma::Result::Quarantined&&!lab.unpins);
        lab.stop=true;
        assert(q.Tick(3)==nq::Result::Ok&&q.Take(a,f,state)==nq::Result::Ok&&state==nq::State::Failed);
        assert(!lab.writes&&!lab.permit.token&&lab.unpins==0);
        assert(lab.broker.RevokeOwner(a)==dma::Result::Ok&&lab.unpins==2);
        assert(!lab.broker.TotalCharged());
    }
    std::puts("PASS stale queued and running domain incarnations denied; old pins retained until stop");
    for(unsigned running=0;running<2;++running) {
        Lab lab;nq::Queue q(lab,lab);
        auto src=lab.Allocate(a,100,dma::Access::DeviceRead),dst=lab.Allocate(a,100,dma::Access::DeviceWrite);
        nq::Fence f{};nq::State state{};dma::BusSpan span{};dma::Handle denied{};
        assert(q.Enqueue(a,Copy(src,dst),0,100,f)==nq::Result::Ok);
        if(running)assert(q.Tick(1)==nq::Result::Ok&&q.Inspect(a,f)==nq::State::Running);
        // Adapter reports the already mapped destination address for a new
        // lease. Never publish it or let a cached queue permit stay valid.
        assert(lab.broker.BusForKernel(a,dst,span)==dma::Result::Ok);
        lab.forced_bus=span.base;
        assert(lab.broker.Allocate(a,1,dma::Access::DeviceWrite,denied)==dma::Result::Quarantined&&!denied.value);
        assert(lab.broker.TotalCharged()==3*dma::PageSize);
        assert(lab.broker.Release(a,src)==dma::Result::Quarantined&&!lab.unpins);
        assert(q.Tick(2)==nq::Result::Ok);
        if(running) {
            assert(q.Inspect(a,f)==nq::State::Aborting);
            assert(lab.broker.RevokeOwner(a)==dma::Result::Quarantined&&!lab.unpins);
            lab.stop=true;assert(q.Tick(3)==nq::Result::Ok);
        }
        assert(q.Take(a,f,state)==nq::Result::Ok&&state==nq::State::Failed);
        assert(!lab.active.value&&!lab.writes&&!lab.permit.token&&!lab.unpins);
        assert(lab.broker.RevokeOwner(a)==dma::Result::Ok&&lab.unpins==3&&!lab.broker.TotalCharged());
    }
    std::puts("PASS overlapping bus spans revoke queued/running permits; complete owner retirement required");
    for(unsigned running=0;running<2;++running) {
        Lab lab;nq::Queue q(lab,lab);
        auto src=lab.Allocate(a,100,dma::Access::DeviceRead),dst=lab.Allocate(a,100,dma::Access::DeviceWrite);
        nq::Fence f{};nq::State state{};dma::Handle denied{};
        assert(q.Enqueue(a,Copy(src,dst),0,100,f)==nq::Result::Ok);
        if(running)assert(q.Tick(1)==nq::Result::Ok&&q.Inspect(a,f)==nq::State::Running);
        // A different owner receives the source's physical page, despite
        // having a different IOVA and isolated domain. No Map or permit.
        lab.forced_physical=0x100000ull+dma::PageSize;
        assert(lab.broker.Allocate(b,1,dma::Access::DeviceWrite,denied)==dma::Result::Quarantined&&!denied.value);
        assert(lab.broker.TotalCharged()==3*dma::PageSize&&!lab.buffers[2].mapped);
        assert(lab.broker.Release(a,src)==dma::Result::Quarantined&&!lab.unpins);
        assert(q.Tick(2)==nq::Result::Ok);
        if(running) {
            assert(q.Inspect(a,f)==nq::State::Aborting);
            assert(lab.broker.RevokeOwner(a)==dma::Result::Quarantined&&!lab.unpins);
            lab.stop=true;assert(q.Tick(3)==nq::Result::Ok);
        }
        assert(q.Take(a,f,state)==nq::Result::Ok&&state==nq::State::Failed);
        assert(!lab.active.value&&!lab.writes&&!lab.permit.token&&!lab.unpins);
        assert(lab.broker.RevokeAll()==dma::Result::Quarantined&&!lab.unpins);
        assert(lab.broker.TotalCharged()==3*dma::PageSize);
        assert(lab.broker.Allocate(b,1,dma::Access::DeviceWrite,denied)==dma::Result::Quarantined);
    }
    std::puts("PASS physical pin overlap revokes cross-owner queued/running permits and retains ambiguous backing");

}
