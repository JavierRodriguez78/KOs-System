#include <drivers/gpu/native_queue.hpp>
#include <cassert>
#include <cstdio>
#include <deque>
using namespace kos::drivers::gpu::native_queue;

struct Sim final : Authority, Backend {
    struct Permit { Owner owner; bool retained, in_flight; Fence fence; };
    Permit permits[128]{};
    bool closed[32]{};
    bool valid=true, invalidate_on_completion=false;
    uint64_t next=0;
    unsigned acquired=0,released=0,submits=0,polls=0,aborts=0,resets=0,closed_count=0;
    Submission submit=Submission::Accepted;
    Stop abort=Stop::Stopped,reset=Stop::Stopped;
    std::deque<Event> events;
    std::deque<Fence> submitted;
    static constexpr uint32_t logical=8192;

    bool Acquire(Owner o,const Batch& b,Retained& r) override {
        if(o.lifetime>=32 || closed[o.lifetime] || !valid)return false;
        for(unsigned i=0;i<b.count;++i) {
            const auto& c=b.commands[i];
            if(c.destination.value!=o.lifetime*10+2 ||
               c.destination_offset>=logical || c.bytes>logical-c.destination_offset)
                return false;
            if(c.operation==Operation::Copy &&
               (c.source.value!=o.lifetime*10+1 || c.source_offset>=logical ||
                c.bytes>logical-c.source_offset)) return false;
        }
        assert(next<128);
        permits[next]={o,true,false,{}};
        r={++next};++acquired;return true;
    }
    Permit& Get(Owner o,Retained r) {
        assert(r.token&&r.token<=next);
        auto& p=permits[r.token-1];
        assert(p.retained&&p.owner.lifetime==o.lifetime);
        return p;
    }
    bool Valid(Owner o,Retained r) override {
        Get(o,r);return valid&&!closed[o.lifetime];
    }
    void Release(Owner o,Retained r) override {
        auto& p=Get(o,r);assert(!p.in_flight);p.retained=false;++released;
    }
    void CloseOwner(Owner o) override {
        assert(o.lifetime<32);closed[o.lifetime]=true;++closed_count;
    }
    Submission Submit(Owner o,Fence f,const Batch& b,Retained r) override {
        auto& p=Get(o,r);
        assert(!p.in_flight&&ValidBatch(b)&&Valid(o,r));
        ++submits;submitted.push_back(f);
        if(submit==Submission::Accepted||submit==Submission::DeviceLost){
            p.in_flight=true;p.fence=f;
        }
        return submit;
    }
    void Quiesce(Fence f) {
        for(auto& p:permits)
            if(p.in_flight&&p.fence.value==f.value)p.in_flight=false;
    }
    Event Poll() override {
        ++polls;
        if(events.empty())return {EventKind::None,{}};
        auto e=events.front();events.pop_front();
        if(e.kind==EventKind::Complete||e.kind==EventKind::Failed)Quiesce(e.fence);
        if(e.kind==EventKind::Complete && invalidate_on_completion)valid=false;
        return e;
    }
    Stop Abort(Fence f) override {
        ++aborts;
        if(abort==Stop::Stopped)Quiesce(f);
        return abort;
    }
    Stop Reset() override {
        ++resets;
        if(reset==Stop::Stopped)for(auto& p:permits)p.in_flight=false;
        return reset;
    }
    void Signal(Fence f,EventKind k=EventKind::Complete) {events.push_back({k,f});}
};
static Batch Copy(Owner o,uint32_t bytes=4096) {
    Batch b{};
    b.count=1;b.commands[0]={Operation::Copy,{o.lifetime*10+1},{o.lifetime*10+2},0,0,bytes};
    return b;
}
static Batch Clear(Owner o) {
    Batch b{};
    b.count=1;b.commands[0]={Operation::Clear,{}, {o.lifetime*10+2},0,0,4096};
    return b;
}
int main() {
    constexpr Owner a{1},b{2},c{3};
    Fence f{},g{},h{};
    State done{};
    {
        Sim sim;Queue q(sim,sim);Batch bad{};
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        bad=Copy(a);bad.count=MaxOperations+1;
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        bad=Copy(a);bad.commands[0].operation=static_cast<Operation>(4);
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        bad=Copy(a);bad.commands[0].bytes=0;
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        bad=Copy(a);bad.commands[0].source=bad.commands[0].destination;
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        bad=Clear(a);bad.commands[0].source={11};
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        bad=Copy(a);bad.commands[0].source_offset=0xffffff00u;
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        bad=Copy(a,MaxBatchBytes+1);
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        bad=Copy(a,MaxBatchBytes);bad.count=2;bad.commands[1]=bad.commands[0];
        assert(q.Enqueue(a,bad,0,10,f)==Result::Invalid);
        assert(q.Enqueue({},Copy(a),0,10,f)==Result::Invalid);
        assert(q.Enqueue(a,Copy(a),0,0,f)==Result::Invalid);
        assert(q.Enqueue(a,Copy(a),0,MaxDeadlineMs+1,f)==Result::Invalid);
        assert(q.Enqueue(a,Copy(a),~uint64_t(0)-1,2,f)==Result::Invalid);
        assert(!f.value&&!sim.acquired&&!sim.submits);

        // Valid shape, but authority must deny foreign, actual bounds and rights.
        assert(q.Enqueue(a,Copy(b),0,10,f)==Result::Denied);
        bad=Copy(a);bad.commands[0].destination_offset=Sim::logical-1;
        assert(q.Enqueue(a,bad,0,10,f)==Result::Denied);
        bad=Copy(a);bad.commands[0].source={12};bad.commands[0].destination={11};
        assert(q.Enqueue(a,bad,0,10,f)==Result::Denied);
        assert(!sim.acquired&&!q.Occupied());
        assert(q.Enqueue(a,Clear(a),0,10,f)==Result::Ok);
        assert(q.Cancel(a,f,0)==Result::Ok);
        assert(q.Take(a,f,done)==Result::Ok&&done==State::Cancelled);
        assert(sim.acquired==1&&sim.released==1&&!sim.submits);
    }
    {
        Sim sim;Queue q(sim,sim);
        assert(q.Enqueue(a,Copy(a),0,100,f)==Result::Ok);
        assert(q.Enqueue(b,Copy(b),0,100,g)==Result::Ok);
        assert(q.Inspect(b,f)==State::Unknown);
        assert(q.Cancel(b,f,0)==Result::Unknown);
        assert(q.Take(b,f,done)==Result::Unknown);
        // Premature, foreign and duplicate fences are not completion of queued jobs.
        sim.Signal(g);assert(q.Tick(1)==Result::Ok);
        assert(q.Inspect(a,f)==State::Running&&q.Inspect(b,g)==State::Queued);
        assert(q.Take(a,f,done)==Result::Pending&&done==State::Unknown);
        sim.Signal(f);sim.Signal(f);assert(q.Tick(2)==Result::Ok);
        assert(q.Inspect(a,f)==State::Complete&&q.Inspect(b,g)==State::Running);
        assert(sim.released==1&&sim.submitted[0].value==f.value&&sim.submitted[1].value==g.value);
        assert(q.Take(a,f,done)==Result::Ok&&done==State::Complete);
        assert(q.Take(a,f,done)==Result::Unknown);
        sim.Signal(g,EventKind::Failed);assert(q.Tick(3)==Result::Ok);
        assert(q.Take(b,g,done)==Result::Ok&&done==State::Failed);
        assert(!q.Occupied()&&sim.released==2);
        assert(q.Tick(2)==Result::TimeRegression);
        assert(q.Enqueue(a,Copy(a),3,100,h)==Result::Ok&&h.value>g.value);
        sim.submit=Submission::Rejected;assert(q.Tick(4)==Result::Ok);
        assert(q.Take(a,h,done)==Result::Ok&&done==State::Failed&&sim.released==3);
    }
    {
        // A backend may discover replacement/revocation while polling.
        // The positive completion is enough to release the retained lease,
        // never enough to report success for its now-invalid permit.
        Sim sim;Queue q(sim,sim);
        assert(q.Enqueue(a,Copy(a),0,100,f)==Result::Ok&&q.Tick(1)==Result::Ok);
        assert(q.Inspect(a,f)==State::Running&&sim.valid&&sim.released==0);
        sim.invalidate_on_completion=true;
        sim.Signal(f);
        assert(q.Tick(2)==Result::Ok&&!sim.valid);
        assert(q.Take(a,f,done)==Result::Ok&&done==State::Failed);
        assert(sim.released==1&&sim.aborts==0&&!q.Occupied());
    }
    {
        Sim sim;Queue q(sim,sim);
        assert(q.Enqueue(a,Copy(a),0,100,f)==Result::Ok);
        assert(q.Enqueue(a,Copy(a),0,100,g)==Result::Ok);
        assert(q.Enqueue(a,Copy(a),0,100,h)==Result::Full && sim.acquired==2);
        assert(q.Enqueue(b,Copy(b),0,100,h)==Result::Ok);
        assert(q.Tick(1)==Result::Ok);
        sim.abort=Stop::Failed;
        assert(q.Cancel(a,f,2)==Result::Ok);
        assert(q.Tick(3)==Result::Lost);
        assert(q.Inspect(a,f)==State::Quarantined&&q.Inspect(a,g)==State::DeviceLost);
        assert(q.Inspect(b,h)==State::DeviceLost&&sim.released==2);
        assert(q.CloseOwner(a,4)==Result::Ok);
        assert(q.Inspect(a,f)==State::Quarantined&&q.Inspect(a,g)==State::Unknown);
        assert(q.Recover()==Result::Ok&&sim.released==3);
        assert(q.Inspect(a,f)==State::Unknown);
        assert(q.Take(b,h,done)==Result::Ok&&done==State::DeviceLost);
        assert(!q.Occupied());
        assert(q.Enqueue(a,Copy(a),4,100,f)==Result::Denied);
    }
    {
        // Queue capacity, per-owner quota, bounded work per desktop tick.
        Sim sim;Queue q(sim,sim);sim.submit=Submission::Busy;
        Fence all[MaxJobs]{};
        unsigned n=0;
        for(unsigned o=1;o<=4;++o)
            for(unsigned i=0;i<MaxOwnerJobs;++i)
                assert(q.Enqueue({o},Copy({o}),0,100,all[n++])==Result::Ok);
        assert(q.Enqueue({1},Copy({1}),0,100,f)==Result::Full);
        assert(q.Enqueue({5},Copy({5}),0,100,f)==Result::Full);
        unsigned heartbeats=0;
        for(unsigned tick=1;tick<=20;++tick) {
            // Queue remains busy and spurious events flood the bounded poll budget.
            for(unsigned i=0;i<PollBudget+1;++i)sim.Signal({100000+i});
            unsigned p=sim.polls,s=sim.submits;
            assert(q.Tick(tick)==Result::Ok);
            assert(sim.polls-p<=PollBudget&&sim.submits-s==1&&!sim.aborts);
            ++heartbeats; // independent scheduled UI work gets a turn every tick
        }
        assert(heartbeats==20&&q.Occupied()==MaxJobs&&sim.released==0);
        assert(q.Tick(100)==Result::Ok&&sim.released==MaxJobs);
        n=0;
        for(unsigned o=1;o<=4;++o)
            for(unsigned i=0;i<MaxOwnerJobs;++i)
                assert(q.Take({o},all[n++],done)==Result::Ok&&done==State::TimedOut);
        assert(!q.Occupied());
    }
    {
        Sim sim;Queue q(sim,sim);
        assert(q.Enqueue(a,Copy(a),0,20,f)==Result::Ok);
        assert(q.Tick(1)==Result::Ok);
        sim.abort=Stop::Pending;
        assert(q.Cancel(a,f,2)==Result::Ok&&q.Inspect(a,f)==State::Aborting);
        assert(q.Tick(3)==Result::Ok&&sim.released==0);
        sim.Signal(f); // late completion after cancellation cannot report success
        assert(q.Tick(4)==Result::Ok);
        assert(q.Take(a,f,done)==Result::Ok&&done==State::Cancelled);
        assert(sim.released==1);
        assert(q.Enqueue(a,Copy(a),4,10,g)==Result::Ok);
        assert(q.Tick(5)==Result::Ok);
        sim.Signal(g); // completion at deadline loses to timeout
        assert(q.Tick(14)==Result::Ok);
        assert(q.Take(a,g,done)==Result::Ok&&done==State::TimedOut);
        assert(sim.released==2);
        sim.Signal(g); // an old fence may not affect a newer job
        assert(q.Enqueue(b,Copy(b),14,10,h)==Result::Ok);
        assert(q.Tick(15)==Result::Ok&&q.Inspect(b,h)==State::Running);
        assert(q.Cancel(b,h,16)==Result::Ok);
        sim.abort=Stop::Stopped;
        assert(q.Tick(17)==Result::Ok);
        assert(q.Take(b,h,done)==Result::Ok&&done==State::Cancelled);
        assert(sim.released==3);
    }
    {
        Sim sim;Queue q(sim,sim);
        assert(q.Enqueue(a,Copy(a),0,10,f)==Result::Ok);
        assert(q.Tick(1)==Result::Ok);
        assert(q.Enqueue(b,Copy(b),1,100,g)==Result::Ok);
        sim.abort=Stop::Pending;sim.submit=Submission::Busy;
        assert(q.Tick(10)==Result::Ok&&q.Inspect(a,f)==State::Aborting);
        // Abort never finishes: lost device quarantines submitted, fails queued.
        assert(q.Tick(1010)==Result::Lost&&q.Lost());
        assert(q.Inspect(a,f)==State::Quarantined&&q.Inspect(b,g)==State::TimedOut);
        assert(sim.released==1&&q.Take(a,f,done)==Result::Pending);
        assert(q.Enqueue(c,Copy(c),1010,10,h)==Result::Lost);
        sim.reset=Stop::Pending;assert(q.Recover()==Result::Pending&&sim.released==1);
        sim.reset=Stop::Failed;assert(q.Recover()==Result::Lost&&sim.released==1);
        sim.reset=Stop::Stopped;assert(q.Recover()==Result::Ok&&!q.Lost());
        assert(q.Take(a,f,done)==Result::Ok&&done==State::DeviceLost);
        assert(q.Take(b,g,done)==Result::Ok&&done==State::TimedOut);
        assert(sim.released==2);
    }
    {
        Sim sim;Queue q(sim,sim);
        assert(q.Enqueue(a,Copy(a),0,100,f)==Result::Ok);
        assert(q.Enqueue(b,Copy(b),0,100,g)==Result::Ok);
        assert(q.Tick(1)==Result::Ok);
        sim.Signal({},EventKind::DeviceLost);
        assert(q.Tick(2)==Result::Lost);
        assert(q.Inspect(a,f)==State::Quarantined&&q.Inspect(b,g)==State::DeviceLost);
        assert(sim.released==1);
        assert(q.Recover()==Result::Ok&&sim.released==2);
        assert(q.Take(a,f,done)==Result::Ok&&done==State::DeviceLost);
        assert(q.Take(b,g,done)==Result::Ok&&done==State::DeviceLost);
        sim.Signal(f);sim.submit=Submission::DeviceLost;
        assert(q.Enqueue(c,Copy(c),2,100,h)==Result::Ok&&h.value>g.value);
        assert(q.Tick(3)==Result::Lost&&q.Inspect(c,h)==State::Quarantined);
        assert(sim.released==2); // uncertain submission retains memory
        assert(q.Recover()==Result::Ok&&sim.released==3);
        assert(q.Take(c,h,done)==Result::Ok&&done==State::DeviceLost);
    }
    {
        Sim sim;Queue q(sim,sim);
        assert(q.Enqueue(a,Copy(a),0,100,f)==Result::Ok);
        assert(q.Enqueue(a,Copy(a),0,100,g)==Result::Ok);
        assert(q.Tick(1)==Result::Ok);
        assert(q.CloseOwner(a,2)==Result::Ok&&sim.closed_count==1);
        assert(q.Inspect(a,g)==State::Unknown&&q.Inspect(a,f)==State::Aborting);
        assert(sim.released==1);
        assert(q.Enqueue(a,Copy(a),2,100,h)==Result::Denied);
        assert(q.Tick(3)==Result::Ok&&q.Inspect(a,f)==State::Unknown);
        assert(sim.released==2&&!q.Occupied());
        assert(q.Enqueue(b,Copy(b),3,100,h)==Result::Ok);
        sim.valid=false;assert(q.Tick(4)==Result::Ok);
        assert(q.Take(b,h,done)==Result::Ok&&done==State::Failed);
        assert(sim.released==3&&sim.submits==1);
        sim.valid=true;
        assert(q.Enqueue(b,Copy(b),4,100,h)==Result::Ok);
        assert(q.Tick(5)==Result::Ok);
        sim.valid=false;
        assert(q.Tick(6)==Result::Ok);
        assert(q.Take(b,h,done)==Result::Ok&&done==State::Failed);
        assert(sim.released==4);
    }
    std::puts("native GPU queue: typed validation, bounded FIFO/fences, deadline, cancellation, device-loss quarantine/recovery PASS");
}
