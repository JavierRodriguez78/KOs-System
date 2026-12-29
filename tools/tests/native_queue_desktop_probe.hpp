#pragma once
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <drivers/gpu/native_queue.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>

// Only linked into the opt-in desktop integration fixture. Handles designate
// synthetic, owner-scoped buffers, not addresses; no hardware or DMA access.
namespace kos::tests::queue_desktop {
namespace nq = kos::drivers::gpu::native_queue;
using namespace kos::common;
using namespace nq;

inline void CheckContext() {
    uint32_t flags;
    asm volatile("pushfl; popl %0" : "=r"(flags) :: "memory");
    KASSERT(flags & 0x200u);
    KASSERT(!kos::arch::x86::smp::This().irq_depth);
}

class Sim final : public Authority, public Backend {
    struct Permit { Owner owner; bool retained; Fence flight; };
    Permit permits_[16]{};
    unsigned allocated_=0;
    Fence active_{};
    bool signal_=false;
    EventKind event_kind_=EventKind::None;
public:
    bool busy=true;
    Stop abort=Stop::Pending, reset=Stop::Pending;
    unsigned acquires=0, releases=0, polls=0, submissions=0, aborts=0, resets=0;
    static Batch Recipe(Owner owner) {
        Batch b{}; b.count=1;
        b.commands[0]={Operation::Clear,{}, {owner.lifetime*10+2},0,0,64};
        return b;
    }
    bool Acquire(Owner o,const Batch& b,Retained& r) override {
        CheckContext();
        if (!o.lifetime || o.lifetime>4 || b.count!=1 ||
            b.commands[0].operation!=Operation::Clear ||
            b.commands[0].destination.value!=o.lifetime*10+2 ||
            b.commands[0].destination_offset || b.commands[0].bytes!=64 ||
            allocated_>=16) return false;
        permits_[allocated_]={o,true,{}};
        r={++allocated_}; ++acquires; return true;
    }
    Permit& Get(Owner o,Retained r) {
        KASSERT(r.token && r.token<=allocated_);
        auto& p=permits_[r.token-1];
        KASSERT(p.retained && p.owner.lifetime==o.lifetime);
        return p;
    }
    bool Valid(Owner o,Retained r) override {
        CheckContext(); (void)Get(o,r); return true;
    }
    void Release(Owner o,Retained r) override {
        CheckContext(); auto& p=Get(o,r);
        KASSERT(!p.flight.value); p.retained=false; ++releases;
    }
    void CloseOwner(Owner) override { CheckContext(); KASSERT(false); }
    Submission Submit(Owner o,Fence f,const Batch& b,Retained r) override {
        CheckContext(); ++submissions;
        auto& p=Get(o,r);
        KASSERT(ValidBatch(b) && !p.flight.value);
        if(busy || active_.value) return Submission::Busy;
        active_=f; p.flight=f; return Submission::Accepted;
    }
    void Quiesce(Fence f) {
        KASSERT(f.value && f.value==active_.value);
        for (auto& p:permits_) if(p.flight.value==f.value) p.flight={};
        active_={};
    }
    void Signal(EventKind k) {
        KASSERT(active_.value && !signal_);
        event_kind_=k; signal_=true;
    }
    Event Poll() override {
        CheckContext(); ++polls;
        if(!signal_) return {EventKind::None,{}};
        signal_=false; Event e{event_kind_,active_};
        if(e.kind==EventKind::Complete || e.kind==EventKind::Failed) Quiesce(e.fence);
        return e;
    }
    Stop Abort(Fence f) override {
        CheckContext(); ++aborts;
        KASSERT(f.value==active_.value);
        if(abort==Stop::Stopped) Quiesce(f);
        return abort;
    }
    Stop Reset() override {
        CheckContext(); ++resets;
        if(reset==Stop::Stopped && active_.value) Quiesce(active_);
        return reset;
    }
};

class Probe {
    Sim sim_;
    Queue queue_{sim_,sim_};
    Fence jobs_[MaxJobs]{}, f_{}, g_{};
    enum class Phase { Init, Busy, StartDelayed, Delay, Complete, StartAbort, RequestAbort, Abort, Loss, Recover, StartTimeout, Timeout, Done };
    Phase phase_=Phase::Init;
    uint64_t deadline_=0, last_=0;
    uint32_t start_windows_=0, start_keys_=0, start_content_=0;
    unsigned busy_ticks_=0;
    bool saw_window_=false;
    static Owner OwnerFor(unsigned i) { return {i/MaxOwnerJobs+1}; }
    static void Log(const char* line) { kos::console::Logger::Log(line); }
    void Tick(uint64_t now, Result expected=Result::Ok) {
        const auto p=sim_.polls, s=sim_.submissions, a=sim_.aborts;
        KASSERT(queue_.Tick(now)==expected);
        KASSERT(sim_.polls-p<=PollBudget && sim_.submissions-s<=1 &&
                sim_.aborts-a<=MaxJobs);
        CheckContext();
    }
    void Take(Owner owner,Fence f,State expected) {
        State out{};
        KASSERT(queue_.Take(owner,f,out)==Result::Ok && out==expected);
    }
public:
    void Step(uint64_t now,uint32_t windows,uint32_t keys,uint32_t content) {
        if(phase_==Phase::Done) return;
        CheckContext(); KASSERT(now>=last_); last_=now;
        if(phase_==Phase::Init) {
            if(!now || !windows) return;
            start_windows_=windows; start_keys_=keys; start_content_=content;
            for(unsigned i=0;i<MaxJobs;++i)
                KASSERT(queue_.Enqueue(OwnerFor(i),Sim::Recipe(OwnerFor(i)),now,MaxDeadlineMs,jobs_[i])==Result::Ok);
            Fence denied{};
            KASSERT(queue_.Enqueue({1},Sim::Recipe({1}),now,100,denied)==Result::Full && !denied.value);
            deadline_=now+MaxDeadlineMs;
            phase_=Phase::Busy;
            Log("native-queue-desktop: saturated (8/8)");
            return;
        }
        // Every call is a single bounded step in the main GUI service tick.
        // Test harness opens a real application, toggles it, then closes it
        // while the backend keeps returning Busy.
        if(phase_==Phase::Busy) {
            KASSERT(now<deadline_);
            Tick(now); ++busy_ticks_;
            KASSERT(queue_.Occupied()==MaxJobs && !sim_.releases &&
                    queue_.Inspect({1},jobs_[0])==State::Queued);
            if(keys!=start_keys_ && content!=start_content_ && windows>start_windows_) saw_window_=true;
            if(!saw_window_ || windows>start_windows_ || busy_ticks_<3) return;
            Log("native-queue-desktop: actual window lifecycle during saturated queue PASS");
            for(unsigned i=1;i<MaxJobs;++i) {
                KASSERT(queue_.Cancel(OwnerFor(i),jobs_[i],now)==Result::Ok);
                Take(OwnerFor(i),jobs_[i],State::Cancelled);
            }
            sim_.busy=false; phase_=Phase::StartDelayed; return;
        }
        if(phase_==Phase::StartDelayed) {
            Tick(now); KASSERT(queue_.Inspect({1},jobs_[0])==State::Running);
            phase_=Phase::Delay; return;
        }
        if(phase_==Phase::Delay) {
            // At least one separate UI service tick before a completion arrives.
            Tick(now); KASSERT(queue_.Inspect({1},jobs_[0])==State::Running);
            phase_=Phase::Complete; return;
        }
        if(phase_==Phase::Complete) {
            sim_.Signal(EventKind::Complete); Tick(now);
            Take({1},jobs_[0],State::Complete);
            phase_=Phase::StartAbort; return;
        }
        if(phase_==Phase::StartAbort) {
            KASSERT(queue_.Enqueue({2},Sim::Recipe({2}),now,5000,f_)==Result::Ok);
            KASSERT(queue_.Enqueue({2},Sim::Recipe({2}),now,5000,g_)==Result::Ok);
            Tick(now); KASSERT(queue_.Inspect({2},f_)==State::Running);
            phase_=Phase::RequestAbort; return;
        }
        if(phase_==Phase::RequestAbort) {
            KASSERT(queue_.Cancel({2},f_,now)==Result::Ok);
            Tick(now); KASSERT(queue_.Inspect({2},f_)==State::Aborting);
            phase_=Phase::Abort; return;
        }
        if(phase_==Phase::Abort) {
            sim_.abort=Stop::Stopped; Tick(now); Take({2},f_,State::Cancelled);
            KASSERT(queue_.Inspect({2},g_)==State::Running);
            phase_=Phase::Loss; return;
        }
        if(phase_==Phase::Loss) {
            sim_.Signal(EventKind::DeviceLost); Tick(now,Result::Lost);
            KASSERT(queue_.Inspect({2},g_)==State::Quarantined && sim_.releases+1==sim_.acquires);
            KASSERT(queue_.Recover()==Result::Pending && sim_.releases+1==sim_.acquires);
            phase_=Phase::Recover; return;
        }
        if(phase_==Phase::Recover) {
            sim_.reset=Stop::Stopped; KASSERT(queue_.Recover()==Result::Ok);
            Take({2},g_,State::DeviceLost);
            phase_=Phase::StartTimeout; return;
        }
        if(phase_==Phase::StartTimeout) {
            KASSERT(queue_.Enqueue({3},Sim::Recipe({3}),now,100,f_)==Result::Ok);
            deadline_=now+100; Tick(now);
            KASSERT(queue_.Inspect({3},f_)==State::Running);
            phase_=Phase::Timeout; return;
        }
        KASSERT(phase_==Phase::Timeout);
        if(now<deadline_) { Tick(now); return; }
        // A late completion must not turn a timed-out job into success.
        sim_.Signal(EventKind::Complete); Tick(now);
        Take({3},f_,State::TimedOut);
        KASSERT(!queue_.Occupied() && !queue_.Lost() && sim_.acquires==sim_.releases &&
                sim_.aborts>=2 && sim_.resets==2);
        Log("native-queue-desktop: delayed fence + cancel + loss/quarantine + late timeout + IRQ-on PASS");
        phase_=Phase::Done;
    }
};
}
