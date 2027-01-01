#pragma once
#include <lib/libc/stdint.h>

namespace kos::net {
// Fixed-size handoff between the syscall side and the TCP worker. All methods
// require external serialization. Only copied bytes, never user pointers or
// PCB addresses, cross this boundary. A worker must release the lock while
// servicing a Job and acknowledge Abort only after disposing of its PCB.
enum class UserTcpOp : uint8_t { Connect, Read, Write, Close, Abort, Listen, Accept };
inline constexpr unsigned UserTcpMaxBytes = 512;
struct UserTcpCommand {
    UserTcpOp op{};
    uint32_t ipv4{};
    uint16_t port{}, count{}, timeout_ms{};
    // Set only by the kernel's ipinfo launcher (tcp_ipv4::WhoisExchange):
    // a Connect checked against the WHOIS policy. Syscalls never set it.
    bool kernel_whois{};
    // Set only for the ipinfo applet's RDAP (OpenMailboxIpinfo), after
    // the kernel checked the server against its launcher's choice
    bool ipinfo_rdap{};
    // Set only for KOs Browser's streams (OpenMailboxBrowser): the
    // BrowserEndpoint policy, ports 80 and 443 of public addresses
    bool browser{};
    // Listen only: 0.0.0.0 (every interface) is a valid address here
    bool any_address{};
    uint8_t bytes[UserTcpMaxBytes]{};
};
struct UserTcpJob {
    unsigned slot{};
    uint32_t handle{}, ticket{};
    UserTcpCommand command{};
};
struct UserTcpReply {
    int32_t result{};
    uint16_t count{};
    uint8_t bytes[UserTcpMaxBytes]{};
};

// Streams: physical stream slots shared by outgoing and accepted streams.
// The listener has a separate, single slot after them.
template <unsigned Streams>
class BasicUserTcpMailbox {
public:
    static_assert(Streams >= 1, "at least one stream slot");
    static constexpr unsigned StreamSlots = Streams, Slots = StreamSlots + 1, MaxBytes = UserTcpMaxBytes;
    static constexpr uint16_t MinReadTimeoutMs = 100, MaxReadTimeoutMs = 5000;
    using Op = UserTcpOp;
    using Command = UserTcpCommand;
    using Job = UserTcpJob;
    using Reply = UserTcpReply;

    enum class ListenerOpen { Open, Busy, Draining, Capacity, Invalid };
    struct ListenerResult {
        ListenerOpen status;
        uint32_t handle{};
    };

    ListenerResult open_listener(uint32_t owner, const Command& command, uint32_t uid) {
        if (!owner || command.op != Op::Listen || !valid(command)) return {ListenerOpen::Invalid};
        auto& e = entries_[StreamSlots];
        if (e.state == State::AbortPending || e.state == State::Aborting)
            return {ListenerOpen::Draining};
        if (e.state != State::Free) return {ListenerOpen::Busy};
        if (!can_issue()) return {ListenerOpen::Capacity};
        return {ListenerOpen::Open, start(e, owner, command, uid)};
    }

    // Owner is a nonzero process-instance ID from the kernel. Outgoing
    // connect remains one per owner; accepted streams share the same
    // physical stream slots and do not count as that owner's connect.
    uint32_t open(uint32_t owner, const Command& command, uint32_t uid = 0xffffffffu) {
        if (command.op == Op::Listen) return open_listener(owner, command, uid).handle;
        if (!owner || command.op != Op::Connect || !valid(command) || !can_issue()) return 0;
        for (unsigned i = 0; i < StreamSlots; ++i)
            if (entries_[i].owner == owner && entries_[i].outgoing) return 0;
        for (unsigned i = 0; i < StreamSlots; ++i)
            if (entries_[i].state == State::Free) {
                entries_[i].outgoing = true;
                return start(entries_[i], owner, command, uid);
            }
        return 0;
    }

    // Stream slots in use, or reserved for an unread accept result
    unsigned owner_streams(uint32_t owner) const {
        unsigned count = 0;
        for (unsigned i = 0; i < StreamSlots; ++i)
            if (owner && entries_[i].owner == owner && entries_[i].state != State::Free) ++count;
        return count;
    }

    bool submit(uint32_t owner, uint32_t handle, const Command& command) {
        auto* entry = find(owner, handle);
        if (!entry || entry->state != State::Idle || !valid(command) || !can_issue())
            return false;
        const bool listener = entry == &entries_[StreamSlots];
        if (command.op != Op::Close &&
            (listener ? command.op != Op::Accept : command.op != Op::Read && command.op != Op::Write))
            return false;
        queue(*entry, command, ++sequence_);
        return true;
    }

    // Only the worker calls this, after a real connection is available.
    // It may attach that PCB to stream_slot before servicing another job.
    // No owner can use the child until the listener's result is copied
    // successfully and acknowledged. With no room, leave the job running.
    bool finish_accept(const Job& job, unsigned& stream_slot, uint32_t& stream_handle) {
        if (job.slot != StreamSlots || job.command.op != Op::Accept || !can_issue()) return false;
        auto& listener = entries_[StreamSlots];
        if (listener.state != State::Running || listener.command.op != Op::Accept ||
            listener.handle != job.handle || listener.ticket != job.ticket) return false;
        for (unsigned i = 0; i < StreamSlots; ++i) {
            auto& child = entries_[i];
            if (child.state != State::Free) continue;
            child.owner = listener.owner;
            child.uid = listener.uid;
            child.outgoing = false;
            child.handle = ++sequence_;
            child.ticket = child.handle;
            child.state = State::Reserved;
            listener.reply = {};
            listener.reply.result = int32_t(child.handle);
            listener.state = State::Ready;
            stream_slot = i;
            stream_handle = child.handle;
            return true;
        }
        return false;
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
            reply.count > MaxBytes || (e.command.op == Op::Accept && reply.result >= 0) ||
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
            ((e->command.op == Op::Connect || e->command.op == Op::Listen) && e->reply.result < 0)) {
            // Require worker cleanup even if the operation already freed PCB.
            abort(*e);
        } else {
            if (e->command.op == Op::Accept && e->reply.result > 0) {
                auto* child = reserved_child(*e);
                if (!child) return false;
                child->state = State::Idle;
            }
            e->command = {};
            e->reply = {};
            e->state = State::Idle;
        }
        return true;
    }

    bool owns(uint32_t owner, uint32_t handle) { return find(owner, handle) != nullptr; }

    // The owner still has an entry, maybe one the worker is disposing of
    bool holds(uint32_t owner) const {
        for (const auto& e : entries_)
            if (owner && e.owner == owner && e.state != State::Free) return true;
        return false;
    }

    // Includes invalidated handles until the worker has disposed of their state.
    unsigned occupied_slots() const {
        unsigned count = 0;
        for (const auto& entry : entries_) if (entry.state != State::Free) ++count;
        return count;
    }

    // Diagnostics are keyed to the exact live handle, not to a reusable slot.
    // Called with the mailbox lock; the UID comes from the kernel at open.
    bool diagnostic_owner(unsigned slot, uint32_t handle, uint32_t& uid) const {
        if (slot >= Slots || !handle) return false;
        const auto& e = entries_[slot];
        if (e.handle != handle || e.uid == 0xffffffffu || e.state == State::Free ||
            e.state == State::Reserved || e.state == State::AbortPending || e.state == State::Aborting ||
            (slot == StreamSlots && e.command.op == Op::Listen) ||
            (e.state == State::Ready && e.command.op == Op::Close && e.reply.result == 0))
            return false;
        uid = e.uid;
        return true;
    }

    bool cancel(uint32_t owner, uint32_t handle) {
        auto* e = find(owner, handle);
        if (!e) return false;
        if (auto* child = reserved_child(*e)) abort(*child);
        abort(*e);
        return true;
    }

    void owner_exited(uint32_t owner) {
        if (!owner) return;
        for (auto& e : entries_)
            if (e.owner == owner) abort(e);
    }

private:
    enum class State : uint8_t { Free, Pending, Running, Ready, Idle, Reserved, AbortPending, Aborting };
    struct Entry {
        State state{};
        uint32_t owner{}, handle{}, ticket{}, uid{0xffffffffu};
        bool outgoing{};   // opened by Connect, not by an accept
        Command command{};
        Reply reply{};
    };
    Entry entries_[Slots]{};
    uint32_t sequence_{};
    bool can_issue() const { return sequence_ < 0x7fffffffu; }
    static bool valid(const Command& c) {
        switch (c.op) {
        case Op::Connect: return c.ipv4 && c.port && !c.any_address && !c.count &&
                                 c.timeout_ms >= 100 && c.timeout_ms <= 5000;
        case Op::Read:
            return !c.ipv4 && !c.port && c.count && c.count <= MaxBytes &&
                   (!c.timeout_ms || (c.timeout_ms >= MinReadTimeoutMs &&
                                      c.timeout_ms <= MaxReadTimeoutMs));
        case Op::Write:
            return !c.ipv4 && !c.port && !c.timeout_ms && c.count && c.count <= MaxBytes;
        case Op::Listen: return (c.any_address ? !c.ipv4 : c.ipv4 != 0) && c.port && !c.count && !c.timeout_ms;
        case Op::Accept: return !c.ipv4 && !c.port && !c.count &&
                                c.timeout_ms >= 100 && c.timeout_ms <= 5000;
        case Op::Close: return !c.ipv4 && !c.port && !c.timeout_ms && !c.count;
        default: return false;
        }
    }
    static void queue(Entry& e, const Command& c, uint32_t ticket) {
        e.ticket = ticket;
        e.command = c;
        e.state = State::Pending;
    }
    uint32_t start(Entry& e, uint32_t owner, const Command& c, uint32_t uid) {
        e.owner = owner;
        e.uid = uid;
        e.handle = ++sequence_;
        queue(e, c, e.handle);
        return e.handle;
    }
    Entry* reserved_child(const Entry& listener) {
        if (listener.state != State::Ready || listener.command.op != Op::Accept ||
            listener.reply.result <= 0) return nullptr;
        for (unsigned i = 0; i < StreamSlots; ++i) {
            auto& child = entries_[i];
            if (child.state == State::Reserved && child.owner == listener.owner &&
                child.handle == uint32_t(listener.reply.result)) return &child;
        }
        return nullptr;
    }
    Entry* find(uint32_t owner, uint32_t handle) {
        if (!owner || !handle) return nullptr;
        for (auto& e : entries_)
            if (e.owner == owner && e.handle == handle &&
                e.state != State::Reserved && e.state != State::AbortPending &&
                e.state != State::Aborting) return &e;
        return nullptr;
    }
    static void abort(Entry& e) {
        if (e.state == State::AbortPending || e.state == State::Aborting) return;
        e.command = {};
        e.reply = {};
        e.state = State::AbortPending;
    }
};
using UserTcpMailbox = BasicUserTcpMailbox<2>;
}
