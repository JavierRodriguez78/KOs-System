#pragma once
// x86-64 processes (#385, tracker #378): the decisions, without the CPU.
//
// - Table: fixed slots, pids from 1 and never handed out twice while the
//   old one is still in the table; create, exit (zombie until its parent
//   waits), wait (a zombie child is reaped at once, else the parent blocks),
//   sleep, round-robin choice of the next ready process. A child whose
//   parent is gone is reaped by the kernel when it ends.
// - The frame a process resumes with must be a Ring 3 frame: user code and
//   stack selectors, IF on, IOPL 0, user-half RIP and RSP. An invalid saved
//   frame must never run; live invalid user state is
//   reported as a task fault, with no Ring 0 fallback.
// - Dispatch(): the syscall ABI of kos/user_syscall64.h. Every argument is
//   checked here; what touches the machine goes through Env.
//
// Pure: the kernel (kernel/arch/x86_64/process64.cpp) and the host tests
// (kernel/tests/process/test_x64_process.cpp) run the same code.
#include <common/types.hpp>
#include <kos/user_syscall64.h>
#include <memory/uaccess64.hpp>

namespace kos::x64proc {
using kos::common::int64_t;
using kos::common::uint8_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint32_t kMaxProcesses = 16;

enum class State : uint8_t { Free, Ready, Running, Sleeping, Waiting, Zombie };

inline const char* StateName(State s) {
    switch (s) {
    case State::Free: return "free";
    case State::Ready: return "ready";
    case State::Running: return "running";
    case State::Sleeping: return "sleeping";
    case State::Waiting: return "waiting";
    case State::Zombie: return "zombie";
    }
    return "?";
}

struct End {
    uint32_t how = 0;         // KOS64_END_*
    uint32_t code = 0;        // exit code, or the vector
    uint32_t error = 0;       // the CPU's error code of a fault
    uint64_t address = 0;     // CR2 of a #PF
};

struct Slot {
    State state = State::Free;
    uint32_t pid = 0;
    uint32_t parent = 0;      // 0: none (the kernel's, or its parent is gone)
    uint32_t wait_for = 0;    // Waiting: that pid, 0 for any child
    uint64_t wake = 0;        // Sleeping: the tick to wake at
    End end;                  // Zombie
};

// A wait that completed: the waiter (slot), the child's pid and end
struct Reaped {
    int waiter = -1;
    uint32_t pid = 0;
    End end;
};

enum class WaitResult : uint8_t { Reaped, NoChild, Blocked };

class Table {
public:
    // A new Ready process; its slot, -1 when the table is full.
    int Create(uint32_t parent) {
        int slot = -1;
        for (uint32_t i = 0; i < kMaxProcesses; ++i)
            if (s_[i].state == State::Free) { slot = int(i); break; }
        if (slot < 0) return -1;
        uint32_t pid = next_pid_;
        while (pid == 0 || Find(pid) >= 0) pid = pid >= 0x7FFFFFFFu ? 1 : pid + 1;
        next_pid_ = pid >= 0x7FFFFFFFu ? 1 : pid + 1;
        s_[slot] = Slot{};
        s_[slot].state = State::Ready;
        s_[slot].pid = pid;
        s_[slot].parent = parent;
        return slot;
    }
    // The slot of a process still in the table (zombies too), -1 if none
    int Find(uint32_t pid) const {
        if (!pid) return -1;
        for (uint32_t i = 0; i < kMaxProcesses; ++i)
            if (s_[i].state != State::Free && s_[i].pid == pid) return int(i);
        return -1;
    }
    const Slot& operator[](int slot) const { return s_[slot]; }
    uint32_t Pid(int slot) const { return s_[slot].pid; }
    uint32_t Parent(int slot) const { return s_[slot].parent; }
    State StateOf(int slot) const { return s_[slot].state; }
    void SetRunning(int slot) { s_[slot].state = State::Running; }
    void SetReady(int slot) { s_[slot].state = State::Ready; }

    uint32_t Live() const {
        uint32_t n = 0;
        for (const Slot& x : s_) n += x.state != State::Free;
        return n;
    }

    // The process in `slot` ends. Its children lose their parent (zombies
    // among them are reaped now: `freed` counts them, their slots are free).
    // If its parent waits for it, the parent gets the result (returned)
    // and the child's slot is free; if it has a parent that does not wait,
    // it stays a zombie; with no parent it is freed at once.
    Reaped Exit(int slot, End end, uint32_t* freed = nullptr, int* freed_slots = nullptr) {
        Slot& me = s_[slot];
        uint32_t n = 0;
        for (uint32_t i = 0; i < kMaxProcesses; ++i) {
            Slot& c = s_[i];
            if (c.state == State::Free || c.parent != me.pid || int(i) == slot) continue;
            c.parent = 0;
            if (c.state == State::Zombie) {
                c = Slot{};
                if (freed_slots) freed_slots[n] = int(i);
                ++n;
            }
        }
        if (freed) *freed = n;
        Reaped r;
        r.pid = me.pid;
        r.end = end;
        const int parent = me.parent ? Find(me.parent) : -1;
        if (parent >= 0 && s_[parent].state == State::Waiting &&
            (s_[parent].wait_for == 0 || s_[parent].wait_for == me.pid)) {
            s_[parent].state = State::Ready;
            s_[parent].wait_for = 0;
            r.waiter = parent;
            me = Slot{};
            return r;
        }
        if (parent < 0) { me = Slot{}; return r; }
        me.state = State::Zombie;
        me.end = end;
        return r;
    }

    // `slot` waits for child `pid` (0: any). Reaped: `out` holds it and its
    // slot is free. NoChild: no such child of the caller. Blocked: the
    // caller is Waiting until Exit() hands it a result.
    WaitResult Wait(int slot, uint32_t pid, Reaped& out) {
        const uint32_t me = s_[slot].pid;
        bool any = false;
        for (uint32_t i = 0; i < kMaxProcesses; ++i) {
            Slot& c = s_[i];
            if (c.state == State::Free || c.parent != me || int(i) == slot) continue;
            if (pid && c.pid != pid) continue;
            any = true;
            if (c.state == State::Zombie) {
                out.waiter = slot;
                out.pid = c.pid;
                out.end = c.end;
                c = Slot{};
                return WaitResult::Reaped;
            }
        }
        if (!any) return WaitResult::NoChild;
        s_[slot].state = State::Waiting;
        s_[slot].wait_for = pid;
        return WaitResult::Blocked;
    }

    // A slot made by Create() that never ran (its image could not be built)
    void Discard(int slot) { s_[slot] = Slot{}; }

    void Sleep(int slot, uint64_t until) {
        s_[slot].state = State::Sleeping;
        s_[slot].wake = until;
    }
    // Sleepers due at `now` become Ready; their slots in `woken` (up to cap)
    uint32_t Wake(uint64_t now, int* woken, uint32_t cap) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < kMaxProcesses; ++i) {
            if (s_[i].state != State::Sleeping || s_[i].wake > now) continue;
            s_[i].state = State::Ready;
            if (n < cap) woken[n] = int(i);
            ++n;
        }
        return n;
    }

    // The next Ready slot after `after` (round robin; -1 starts at 0),
    // `after` itself last; -1 when none is ready.
    int PickNext(int after) const {
        for (uint32_t k = 1; k <= kMaxProcesses; ++k) {
            const uint32_t i = uint32_t(after + int(k) + int(kMaxProcesses)) % kMaxProcesses;
            if (s_[i].state == State::Ready) return int(i);
        }
        return -1;
    }

private:
    Slot s_[kMaxProcesses];
    uint32_t next_pid_ = 1;
};

// ---- the frame a process resumes with

constexpr uint64_t kUserCs = 0x23, kUserSs = 0x1B;
constexpr uint64_t kFlagIf = 1ull << 9, kFlagIopl = 3ull << 12, kFlagNt = 1ull << 14, kFlagRf = 1ull << 16;
constexpr uint64_t kFlagVm = 1ull << 17, kFlagVif = 1ull << 19, kFlagVip = 1ull << 20;
// What Ring 3 may keep in RFLAGS: CF PF AF ZF SF TF DF OF AC ID
constexpr uint64_t kUserFlags = 0x1u | 0x4u | 0x10u | 0x40u | 0x80u | 0x100u | 0x400u | 0x800u | (1u << 18) | (1u << 21);
constexpr uint64_t kInitialFlags = 0x202;   // IF and the reserved bit 1

inline uint64_t UserFlags(uint64_t f) { return (f & kUserFlags) | kInitialFlags; }

// Split live user return validation into control state and addresses.
// User code can supply invalid flags (e.g. NT) or addresses, neither of
// which may be allowed to reach IRET. Saved frames remain an invariant.
inline bool SafeUserControl(uint64_t cs, uint64_t rflags, uint64_t ss) {
    if (cs != kUserCs || ss != kUserSs) return false;
    if (!(rflags & kFlagIf) || (rflags & (kFlagIopl | kFlagNt | kFlagVm | kFlagVif | kFlagVip))) return false;
    return (rflags & 0x2) != 0;
}
inline uint32_t UserReturnAddressFault(uint64_t rip, uint64_t rsp) {
    if (rip >= vm64::kLowEnd) return 13; // synthetic #GP, no selector
    if (rsp >= vm64::kLowEnd) return 12; // synthetic #SS, no selector
    return 0;
}
inline bool SafeUserFrame(uint64_t rip, uint64_t cs, uint64_t rflags, uint64_t rsp, uint64_t ss) {
    return SafeUserControl(cs, rflags, ss) && UserReturnAddressFault(rip, rsp) == 0;
}

// ---- the syscall ABI

struct Call {
    uint64_t rax, rdi, rsi, rdx;
};

// What the caller does next. Return: resume with `value`. Yield: resume
// later with `value`. Blocked: the process waits (WAIT, SLEEP); the value
// is written when it wakes. Exit: the process is gone.
enum class Next : uint8_t { Return, Yield, Blocked, Exit };
struct Outcome {
    Next next;
    int64_t value;
};

// The machine, for one call of the running process
struct Env {
    virtual uaccess64::Result CopyIn(void* dst, uint64_t capacity, uint64_t user, uint64_t bytes) = 0;
    virtual uaccess64::Result CopyOut(uint64_t user, const void* src, uint64_t bytes) = 0;
    virtual uaccess64::Result CheckOut(uint64_t user, uint64_t bytes) = 0;
    virtual void Console(const char* text, uint32_t bytes) = 0;
    virtual uint64_t UptimeUs() = 0;
    // CPU_INFO (#387): (CPUs online << 16) | the CPU the caller runs on
    virtual int64_t CpuInfo() = 0;
    // A child from built-in program `program`: its pid, or a KOS64_SC_E_*
    virtual int64_t Spawn(uint64_t program, uint64_t arg) = 0;
    // WAIT: Reaped (out filled), NoChild, or Blocked (the kernel completes it)
    virtual WaitResult Wait(uint32_t pid, uint64_t record, Reaped& out) = 0;
    virtual void Sleep(uint64_t ticks) = 0;
    virtual void Exit(uint32_t code) = 0;
    // The session's operations (#389: files, console input, gfx, EXEC...),
    // served outside this file; version and selector already checked
    virtual Outcome More(uint32_t op, const Call& c) {
        (void)op;
        (void)c;
        return Outcome{Next::Return, KOS64_SC_E_OPERATION};
    }
    virtual ~Env() = default;
};

inline kos64_wait_t WaitRecord(const Reaped& r) {
    kos64_wait_t w{};
    w.pid = r.pid;
    w.how = r.end.how;
    w.code = r.end.code;
    w.error = r.end.error;
    w.address = r.end.address;
    return w;
}

inline int64_t AddressError(uaccess64::Result r) {
    return r == uaccess64::Result::TooLarge ? KOS64_SC_E_ARGUMENT : KOS64_SC_E_ADDRESS;
}

inline Outcome Dispatch(Env& env, const Call& c) {
    const auto ret = [](int64_t v) { return Outcome{Next::Return, v}; };
    if (c.rax >> 32) return ret(KOS64_SC_E_ARGUMENT);
    const uint32_t version = uint32_t(c.rax >> 16), op = uint32_t(c.rax & 0xFFFFu);
    const bool no_args = (c.rdi | c.rsi | c.rdx) == 0;
    if (version == 0 && op == KOS64_SC_DISCOVER) return ret(no_args ? KOS64_SC_ABI_VERSION : KOS64_SC_E_ARGUMENT);
    if (version != KOS64_SC_ABI_VERSION) return ret(KOS64_SC_E_VERSION);
    switch (op) {
    case KOS64_SC_GET_ABI_INFO: {
        if (c.rsi != KOS64_SC_ABI_INFO_SIZE || c.rdx) return ret(KOS64_SC_E_ARGUMENT);
        const kos64_abi_info_t info{KOS64_SC_ABI_INFO_SIZE, KOS64_SC_ABI_VERSION, KOS64_SC_MAX_COPY, 64};
        const uaccess64::Result r = env.CopyOut(c.rdi, &info, sizeof info);
        return ret(r == uaccess64::Result::Ok ? KOS64_SC_OK : AddressError(r));
    }
    case KOS64_SC_YIELD:
        return no_args ? Outcome{Next::Yield, KOS64_SC_OK} : ret(KOS64_SC_E_ARGUMENT);
    case KOS64_SC_CONSOLE_WRITE: {
        if (c.rdi != KOS64_SC_STDOUT) return ret(KOS64_SC_E_HANDLE);
        if (c.rdx > KOS64_SC_MAX_WRITE) return ret(KOS64_SC_E_ARGUMENT);
        char text[KOS64_SC_MAX_WRITE];
        const uaccess64::Result r = env.CopyIn(text, sizeof text, c.rsi, c.rdx);
        if (r != uaccess64::Result::Ok) return ret(AddressError(r));
        env.Console(text, uint32_t(c.rdx));
        return ret(int64_t(c.rdx));
    }
    case KOS64_SC_EXIT:
        if (c.rdi > 255 || c.rsi || c.rdx) return ret(KOS64_SC_E_ARGUMENT);
        env.Exit(uint32_t(c.rdi));
        return Outcome{Next::Exit, 0};
    case KOS64_SC_SLEEP_TICKS:
        if (!c.rdi || c.rdi > KOS64_SC_SLEEP_MAX || c.rsi || c.rdx) return ret(KOS64_SC_E_ARGUMENT);
        env.Sleep(c.rdi);
        return Outcome{Next::Blocked, KOS64_SC_OK};
    case KOS64_SC_UPTIME: {
        if (c.rdx || (c.rdi ? c.rsi != 8 : c.rsi != 0)) return ret(KOS64_SC_E_ARGUMENT);
        const uint64_t us = env.UptimeUs();
        if (!c.rdi) return ret(int64_t(us / 1000));
        const uaccess64::Result r = env.CopyOut(c.rdi, &us, sizeof us);
        return ret(r == uaccess64::Result::Ok ? KOS64_SC_OK : AddressError(r));
    }
    case KOS64_SC_CPU_INFO:
        return ret(no_args ? env.CpuInfo() : KOS64_SC_E_ARGUMENT);
    case KOS64_SC_SPAWN:
        if (c.rdx) return ret(KOS64_SC_E_ARGUMENT);
        return ret(env.Spawn(c.rdi, c.rsi));
    case KOS64_SC_WAIT: {
        if (c.rdi > 0x7FFFFFFFu || c.rdx != KOS64_SC_WAIT_SIZE) return ret(KOS64_SC_E_ARGUMENT);
        // The record is checked before anything changes: a bad pointer
        // neither reaps a child nor blocks
        const uaccess64::Result r = env.CheckOut(c.rsi, KOS64_SC_WAIT_SIZE);
        if (r != uaccess64::Result::Ok) return ret(AddressError(r));
        Reaped got;
        switch (env.Wait(uint32_t(c.rdi), c.rsi, got)) {
        case WaitResult::NoChild: return ret(KOS64_SC_E_HANDLE);
        case WaitResult::Blocked: return Outcome{Next::Blocked, 0};
        case WaitResult::Reaped: {
            const kos64_wait_t w = WaitRecord(got);
            const uaccess64::Result r2 = env.CopyOut(c.rsi, &w, sizeof w);
            return ret(r2 == uaccess64::Result::Ok ? int64_t(got.pid) : AddressError(r2));
        }
        }
        return ret(KOS64_SC_E_OPERATION);
    }
    default:
        return env.More(op, c);
    }
}

}  // namespace kos::x64proc
