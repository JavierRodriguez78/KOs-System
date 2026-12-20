#pragma once
#include <lib/libc/stdint.h>

namespace kos::net {
// Fixed-size handoff between the syscall side and the TCP worker. All methods
// require external serialization. Only copied bytes, never user pointers or
// PCB addresses, cross this boundary. A worker must release the lock while
// servicing a Job and acknowledge Abort only after disposing of its PCB.
class UserTcpMailbox {
public:
    static constexpr unsigned Slots = 2, MaxBytes = 512;
    enum class Op : uint8_t { Connect, Read, Write, Close, Abort };
    struct Command {
        Op op{};
        uint32_t ipv4{};
        uint16_t port{}, count{}, timeout_ms{};
        uint8_t bytes[MaxBytes]{};
    };
    struct Job {
        unsigned slot{};
        uint32_t handle{}, ticket{};
        Command command{};
    };
    struct Reply {
        int32_t result{};
        uint16_t count{};
        uint8_t bytes[MaxBytes]{};
    };

    // The owner is a nonzero process-instance ID from the kernel, not a UID
    // or a value supplied by the caller. One socket per owner in this pilot.
    uint32_t open(uint32_t owner, const Command& command, uint32_t uid = 0xffffffffu) {
        if (!owner || command.op != Op::Connect || !valid(command) || !can_issue()) return 0;
        for (const auto& entry : entries_) if (entry.owner == owner) return 0;
        for (auto& entry : entries_) {
            if (entry.state != State::Free) continue;
            entry.owner = owner;
            entry.uid = uid;
            entry.handle = ++sequence_;
            queue(entry, command, entry.handle);
            return entry.handle;
        }
        return 0;
    }

    bool submit(uint32_t owner, uint32_t handle, const Command& command) {
        auto* entry = find(owner, handle);
        if (!entry || entry->state != State::Idle || command.op == Op::Connect ||
            !valid(command) || !can_issue()) return false;
        queue(*entry, command, ++sequence_);
        return true;
    }

    bool take(unsigned slot, Job& job) {
        if (slot >= Slots) return false;
        auto& e = entries_[slot];
        if (e.state != State::Pending && e.state != State::AbortPending) return false;
        job = {slot, e.handle, e.ticket, e.command};
        if (e.state == State::AbortPending) {
            job.command = {};
            job.command.op = Op::Abort;
            e.state = State::Aborting;
        } else {
            e.state = State::Running;
        }
        return true;
    }

    bool finish(const Job& job, const Reply& reply) {
        if (job.slot >= Slots) return false;
        auto& e = entries_[job.slot];
        if (!e.handle || e.handle != job.handle || e.ticket != job.ticket) return false;
        if (job.command.op == Op::Abort && e.state == State::Aborting) {
            e = {};
            return true;
        }
        if (e.state != State::Running || job.command.op != e.command.op ||
            reply.count > MaxBytes ||
            (reply.count && (e.command.op != Op::Read || reply.result < 0 ||
                             reply.count > e.command.count ||
                             uint32_t(reply.result) != reply.count))) return false;
        e.reply = reply;
        e.state = State::Ready;
        return true;
    }

    // Peek and acknowledge are separate so a failed copy to user memory does
    // not silently discard a result or the bytes already read from TCP.
    bool peek(uint32_t owner, uint32_t handle, Reply& result, uint32_t& ticket) {
        const auto* e = find(owner, handle);
        if (!e || e->state != State::Ready) return false;
        result = e->reply;
        ticket = e->ticket;
        return true;
    }

    bool acknowledge(uint32_t owner, uint32_t handle, uint32_t ticket) {
        auto* e = find(owner, handle);
        if (!e || e->state != State::Ready || e->ticket != ticket) return false;
        if ((e->command.op == Op::Close && e->reply.result == 0) ||
            (e->command.op == Op::Connect && e->reply.result < 0)) {
            // Require worker cleanup even if the operation already freed PCB.
            abort(*e);
        } else {
            e->command = {};
            e->reply = {};
            e->state = State::Idle;
        }
        return true;
    }

    bool owns(uint32_t owner, uint32_t handle) { return find(owner, handle) != nullptr; }

    // Diagnostics are keyed to the exact live handle, not to a reusable slot.
    // Called with the mailbox lock; the UID comes from the kernel at open.
    bool diagnostic_owner(unsigned slot, uint32_t handle, uint32_t& uid) const {
        if (slot >= Slots || !handle) return false;
        const auto& e = entries_[slot];
        if (e.handle != handle || e.uid == 0xffffffffu || e.state == State::Free ||
            e.state == State::AbortPending || e.state == State::Aborting ||
            (e.state == State::Ready && e.command.op == Op::Close && e.reply.result == 0))
            return false;
        uid = e.uid;
        return true;
    }

    bool cancel(uint32_t owner, uint32_t handle) {
        auto* e = find(owner, handle);
        if (!e) return false;
        abort(*e);
        return true;
    }

    void owner_exited(uint32_t owner) {
        if (!owner) return;
        for (auto& e : entries_)
            if (e.owner == owner) abort(e);
    }

private:
    enum class State : uint8_t { Free, Pending, Running, Ready, Idle, AbortPending, Aborting };
    struct Entry {
        State state{};
        uint32_t owner{}, handle{}, ticket{}, uid{0xffffffffu};
        Command command{};
        Reply reply{};
    };
    Entry entries_[Slots]{};
    uint32_t sequence_{};
    bool can_issue() const { return sequence_ < 0x7fffffffu; }
    static bool valid(const Command& c) {
        switch (c.op) {
        case Op::Connect: return c.ipv4 && c.port && !c.count &&
                                 c.timeout_ms >= 100 && c.timeout_ms <= 5000;
        case Op::Read: case Op::Write:
            return !c.ipv4 && !c.port && !c.timeout_ms && c.count && c.count <= MaxBytes;
        case Op::Close: return !c.ipv4 && !c.port && !c.timeout_ms && !c.count;
        default: return false;
        }
    }
    static void queue(Entry& e, const Command& c, uint32_t ticket) {
        e.ticket = ticket;
        e.command = c;
        e.state = State::Pending;
    }
    Entry* find(uint32_t owner, uint32_t handle) {
        if (!owner || !handle) return nullptr;
        for (auto& e : entries_)
            if (e.owner == owner && e.handle == handle &&
                e.state != State::AbortPending && e.state != State::Aborting) return &e;
        return nullptr;
    }
    static void abort(Entry& e) {
        if (e.state == State::AbortPending || e.state == State::Aborting) return;
        e.command = {};
        e.reply = {};
        e.state = State::AbortPending;
    }
};
}
