#pragma once
#include <drivers/gpu/native_dma.hpp>

namespace kos::drivers::gpu::native_queue {
using namespace kos::common;
using native_dma::Owner;
using native_dma::Handle;

// Kernel-built, typed recipes only; no raw command words or addresses.
constexpr unsigned MaxOperations = 4;
constexpr unsigned MaxJobs = 8;
constexpr unsigned MaxOwnerJobs = 2;
constexpr unsigned PollBudget = 4;
constexpr uint32_t MaxBatchBytes = 256 * 1024;
constexpr uint64_t MaxDeadlineMs = 60000;
constexpr uint64_t AbortGraceMs = 1000;
enum class Operation : uint8_t { Copy, Clear };
struct Command {
    Operation operation;
    Handle source, destination;
    uint32_t source_offset, destination_offset, bytes;
};
struct Batch { unsigned count; Command commands[MaxOperations]; };
struct Fence { uint64_t value; };
struct Retained { uint64_t token; }; // opaque authority-owned buffer reference

inline bool ValidRange(uint32_t offset,uint32_t bytes) {
    return bytes && offset<native_dma::MaxBuffer && bytes<=native_dma::MaxBuffer-offset;
}
inline bool ValidBatch(const Batch& b) {
    if (!b.count || b.count>MaxOperations) return false;
    uint32_t total=0;
    for (unsigned i=0;i<b.count;++i) {
        const auto& c=b.commands[i];
        if (!c.destination.value || !ValidRange(c.destination_offset,c.bytes) ||
            c.bytes>MaxBatchBytes-total) return false;
        if (c.operation==Operation::Copy) {
            // Initially disallow aliasing, including in-place copies.
            if (!c.source.value || c.source.value==c.destination.value ||
                !ValidRange(c.source_offset,c.bytes)) return false;
        } else if (c.operation==Operation::Clear) {
            if (c.source.value || c.source_offset) return false;
        } else return false;
        total+=c.bytes;
    }
    return true;
}

// All authority calls are bounded and nonblocking.
// The future #301 authority atomically validates all actual buffer sizes,
// owner lifetimes, read/write rights and aliasing, synchronizes for device,
// retains every referenced lease and returns a nonzero unique permit. On
// false nothing is retained. Valid rechecks live domain and permit just
// before submission, while running, and again before publishing success
// from a positive completion. Release drops references, not unverified physical
// mappings; completion/abort/reset must prove DMA quiescence first.
// CloseOwner prevents new admission without releasing any in-flight permit.
// No production authority exists; host/guest test fixtures use simulation.
class Authority {
public:
    virtual bool Acquire(Owner,const Batch&,Retained&)=0;
    virtual bool Valid(Owner,Retained)=0;
    virtual void Release(Owner,Retained)=0;
    virtual void CloseOwner(Owner)=0;
protected:
    ~Authority()=default;
};

enum class Submission : uint8_t { Accepted, Busy, Rejected, DeviceLost };
enum class EventKind : uint8_t { None, Complete, Failed, DeviceLost };
struct Event { EventKind kind; Fence fence; };
enum class Stop : uint8_t { Stopped, Pending, Failed };

// All callbacks MUST be bounded and nonblocking. Accepted transfers
// ownership until a matching completion or a confirmed stop/reset.
// Busy/Rejected guarantee no new work was accepted. Complete/Failed events
// certify that the named fence can no longer access its memory (including
// invalidation/coherency obligations). DeviceLost certifies nothing.
// Stopped on Abort or Reset is a positive quiescence proof, never a guess.
// The backend consumes validated typed recipes and retained permits, not
// packets from Ring 3, and must not enable bus mastering here.
class Backend {
public:
    virtual Submission Submit(Owner,Fence,const Batch&,Retained)=0;
    virtual Event Poll()=0;
    virtual Stop Abort(Fence)=0;
    virtual Stop Reset()=0;
protected:
    ~Backend()=default;
};

enum class State : uint8_t {
    Unknown, Queued, Running, Aborting, Quarantined,
    Complete, Failed, Cancelled, TimedOut, DeviceLost
};
enum class Result : uint8_t {
    Ok, Invalid, Full, Denied, Unknown, Pending, Lost, TimeRegression
};
inline bool Terminal(State s) {
    return s==State::Complete || s==State::Failed || s==State::Cancelled ||
           s==State::TimedOut || s==State::DeviceLost;
}

// One GPU manager serializes entry points in scheduled process context,
// with interrupts enabled. IRQ handlers may only notify that Tick is due.
// Times come only from the trusted monotonic kernel clock, never from a
// caller-supplied user argument.
// No spinning, blocking wait, scheduler/interrupt manipulation or runtime
// GPU driver is included. This queue must outlive retained/quarantined work.
class Queue {
    struct Job {
        State state;
        Owner owner;
        Fence fence;
        Batch batch;
        Retained permit;
        uint64_t deadline, abort_deadline;
        State abort_result;
        bool discard;
    };
    Authority& authority_;
    Backend& backend_;
    Job jobs_[MaxJobs]{};
    uint64_t next_=0, last_=0;
    bool lost_=false;

    static bool Same(Owner a,Owner b) { return a.lifetime==b.lifetime; }
    bool Time(uint64_t now) {
        if (now<last_) return false;
        last_=now;
        return true;
    }
    Job* Find(Owner o,Fence f) {
        if (!o.lifetime || !f.value) return nullptr;
        for (auto& j:jobs_)
            if (j.state!=State::Unknown && Same(j.owner,o) && j.fence.value==f.value)
                return &j;
        return nullptr;
    }
    Job* Active(Fence f) {
        if (!f.value) return nullptr;
        for (auto& j:jobs_)
            if ((j.state==State::Running || j.state==State::Aborting) &&
                j.fence.value==f.value) return &j;
        return nullptr;
    }
    void Finish(Job& j,State s) {
        // Called only for work never submitted or positively quiesced.
        if (j.permit.token) authority_.Release(j.owner,j.permit);
        j.permit={};
        if (j.discard) j={}; else j.state=s;
    }
    void BeginAbort(Job& j,State result,uint64_t now) {
        j.state=State::Aborting;
        j.abort_result=result;
        j.abort_deadline=now>~uint64_t(0)-AbortGraceMs ? ~uint64_t(0) : now+AbortGraceMs;
    }
    void Lose() {
        lost_=true;
        for (auto& j:jobs_) {
            if (j.state==State::Queued) Finish(j,State::DeviceLost);
            else if (j.state==State::Running || j.state==State::Aborting)
                j.state=State::Quarantined;
        }
    }
public:
    Queue(Authority& a,Backend& b):authority_(a),backend_(b){}
    Queue(const Queue&)=delete;
    Queue& operator=(const Queue&)=delete;
    bool Lost() const { return lost_; }
    unsigned Occupied() const {
        unsigned n=0;
        for (const auto& j:jobs_) if (j.state!=State::Unknown) ++n;
        return n;
    }
    Result Enqueue(Owner o,const Batch& b,uint64_t now,uint64_t timeout,Fence& out) {
        out={};
        if (!o.lifetime || !timeout || timeout>MaxDeadlineMs ||
            now>~uint64_t(0)-timeout || !ValidBatch(b)) return Result::Invalid;
        if (!Time(now)) return Result::TimeRegression;
        if (lost_) return Result::Lost;
        unsigned owned=0;
        Job* free=nullptr;
        for (auto& j:jobs_) {
            if (j.state==State::Unknown && !free) free=&j;
            else if (j.state!=State::Unknown && Same(j.owner,o)) ++owned;
        }
        if (!free || owned>=MaxOwnerJobs || next_==~uint64_t(0)) return Result::Full;
        Batch sanitized{};
        sanitized.count=b.count;
        for (unsigned i=0;i<b.count;++i) sanitized.commands[i]=b.commands[i];
        Retained permit{};
        if (!authority_.Acquire(o,sanitized,permit) || !permit.token) return Result::Denied;
        *free={State::Queued,o,{++next_},sanitized,permit,now+timeout,0,State::Unknown,false};
        out=free->fence;
        return Result::Ok;
    }
    State Inspect(Owner o,Fence f) {
        auto* j=Find(o,f);
        return j?j->state:State::Unknown;
    }
    Result Take(Owner o,Fence f,State& out) {
        out=State::Unknown;
        auto* j=Find(o,f);
        if (!j) return Result::Unknown;
        if (!Terminal(j->state)) return Result::Pending;
        out=j->state; *j={}; return Result::Ok;
    }
    Result Cancel(Owner o,Fence f,uint64_t now) {
        if (!Time(now)) return Result::TimeRegression;
        auto* j=Find(o,f);
        if (!j) return Result::Unknown;
        if (j->state==State::Queued) Finish(*j,now>=j->deadline ? State::TimedOut : State::Cancelled);
        else if (j->state==State::Running) BeginAbort(*j,now>=j->deadline ? State::TimedOut : State::Cancelled,now);
        return Result::Ok;
    }
    Result CloseOwner(Owner o,uint64_t now) {
        if (!o.lifetime) return Result::Invalid;
        if (!Time(now)) return Result::TimeRegression;
        authority_.CloseOwner(o);
        for (auto& j:jobs_) {
            if (j.state==State::Unknown || !Same(j.owner,o)) continue;
            j.discard=true;
            if (Terminal(j.state)) j={};
            else if (j.state==State::Queued) Finish(j,State::Cancelled);
            else if (j.state==State::Running) BeginAbort(j,State::Cancelled,now);
        }
        return Result::Ok;
    }
    Result Tick(uint64_t now) {
        if (!Time(now)) return Result::TimeRegression;
        if (lost_) return Result::Lost;
        // Deadline wins even when a completion arrives at the same tick.
        for (auto& j:jobs_) {
            if (j.state==State::Queued && now>=j.deadline) Finish(j,State::TimedOut);
            else if (j.state==State::Running) {
                if (now>=j.deadline) BeginAbort(j,State::TimedOut,now);
                else if (!authority_.Valid(j.owner,j.permit)) BeginAbort(j,State::Failed,now);
            }
        }
        // Bounded completion drain. Stale, duplicate and premature signals
        // cannot finish an unrelated job or release its retained memory.
        for (unsigned i=0;i<PollBudget;++i) {
            const Event e=backend_.Poll();
            if (e.kind==EventKind::None) break;
            if (e.kind==EventKind::DeviceLost ||
                (e.kind!=EventKind::Complete && e.kind!=EventKind::Failed)) {
                Lose(); return Result::Lost;
            }
            auto* j=Active(e.fence);
            if (!j) continue;
            // Poll can discover a changed domain during the callback.
            // A matching completion proves quiescence, but does not restore
            // the revoked authorization. Revalidate before publishing success;
            // it is now safe to release the permit even when validation fails.
            const State result = j->state==State::Aborting ? j->abort_result :
                e.kind==EventKind::Complete && authority_.Valid(j->owner,j->permit)
                    ? State::Complete : State::Failed;
            Finish(*j,result);
        }
        // At most MaxJobs abort attempts, no wait. A failed abort or
        // expired grace period quarantines all outstanding work.
        for (auto& j:jobs_) if (j.state==State::Aborting) {
            const Stop stop=backend_.Abort(j.fence);
            if (stop==Stop::Stopped) Finish(j,j.abort_result);
            else if (stop!=Stop::Pending || now>=j.abort_deadline) {
                Lose(); return Result::Lost;
            }
        }
        // Submit at most one FIFO job per scheduler tick; Busy returns to UI.
        Job* pending=nullptr;
        for (auto& j:jobs_)
            if (j.state==State::Queued && (!pending || j.fence.value<pending->fence.value))
                pending=&j;
        if (pending) {
            if (!authority_.Valid(pending->owner,pending->permit)) {
                Finish(*pending,State::Failed);
                return Result::Ok;
            }
            const auto sent=backend_.Submit(pending->owner,pending->fence,pending->batch,pending->permit);
            if (sent==Submission::Accepted) pending->state=State::Running;
            else if (sent==Submission::Rejected) Finish(*pending,State::Failed);
            else if (sent!=Submission::Busy) {
                // A failed/lost submission may have reached the device.
                pending->state=State::Running;
                Lose(); return Result::Lost;
            }
        }
        return Result::Ok;
    }
    Result Recover() {
        if (!lost_) return Result::Invalid;
        const Stop result=backend_.Reset(); // one nonblocking step
        if (result==Stop::Pending) return Result::Pending;
        if (result!=Stop::Stopped) return Result::Lost;
        for (auto& j:jobs_) if (j.state==State::Quarantined) Finish(j,State::DeviceLost);
        lost_=false;
        // Fence sequence is never reset. The authority/backend must
        // re-establish isolated domains before accepting any new work.
        return Result::Ok;
    }
};
}
