#include <net/tcp_ipv4.hpp>

#ifdef KOS_TCP_LWIP
#include <arch/x86/hardware/cpu/smp.hpp>
#include <console/logger.hpp>
#include <lib/libc/string.h>
#if defined(KOS_TCP_MEMORY_TEST) || defined(KOS_RING3_TCP_MEMORY_TEST)
#include <lib/stdio.hpp>
#endif
#ifdef KOS_TCP_SS_TEST
#include <net/tcp_inventory.hpp>
#endif
#ifdef KOS_TCP_MAILBOX_TEST
#include <kos/user_syscall.h>
#endif
#ifdef KOS_USER_TCP_CLIENT
#include <net/private_tcp_client.hpp>
#ifdef KOS_USER_NET_WEB
#include <net/web_egress.hpp>
#endif
#ifdef KOS_USER_NET_PRIVATE
#include <kernel/seed_entropy.hpp>
#endif
#endif
#ifdef KOS_USER_TCP_SERVER
#include <net/tcp_server_policy.hpp>
#endif
#include <process/thread_manager.hpp>
#include <process/scheduler.hpp>
#include <process/timer.hpp>
extern "C" {
#include <lwip/init.h>
#include <lwip/ip4.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#if defined(KOS_TCP_MEMORY_TEST) || defined(KOS_RING3_TCP_MEMORY_TEST)
#include <lwip/stats.h>
#endif
#include <lwip/priv/tcp_priv.h>
#include <lwip/tcp.h>
#include <lwip/timeouts.h>
}

namespace kos::services {
extern kos::process::SchedulerTimerHandler* g_timer_handler_for_services;
}

namespace {
uint32_t tcp_now_ms;
#ifdef KOS_USER_NET_PRIVATE
// Only the single TCP worker can prepare or consume this one-shot word.
uint32_t private_isn{};
bool private_isn_ready{};
void clear_private_isn() {
    kos::kernel::entropy::Wipe(&private_isn, sizeof(private_isn));
    private_isn_ready = false;
}
#ifdef KOS_USER_TCP_SERVER
// Passive connections (#615): lwIP takes the ISN inside tcp_listen_input,
// while the worker delivers a SYN, where nothing can be collected first. The
// worker keeps seeded words ready while a server listener is open, and
// delivers a SYN only while at least one is (the loop interface only while
// the reserve is full: one poll carries at most LWIP_LOOPBACK_MAX_PBUFS).
constexpr unsigned passive_isn_capacity = 8;
uint32_t passive_isn[passive_isn_capacity]{};
unsigned passive_isn_count{};
bool refill_passive_isn() {
    while (passive_isn_count < passive_isn_capacity) {
        uint32_t word{};
        const auto seeded = kos::kernel::entropy::ReadSeed(reinterpret_cast<uint8_t*>(&word), sizeof(word));
        if (seeded == KOS_SC_OK) passive_isn[passive_isn_count++] = word;
        kos::kernel::entropy::Wipe(&word, sizeof(word));
        if (seeded != KOS_SC_OK) return false;
    }
    return true;
}
void clear_passive_isn() {
    kos::kernel::entropy::Wipe(passive_isn, sizeof(passive_isn));
    passive_isn_count = 0;
}
#endif
#endif
}
#ifdef KOS_USER_NET_PRIVATE
extern "C" unsigned int kos_lwip_private_isn() {
    // Unexpected call means a broken single-worker/client-only invariant.
    // Do not return a predictable sequence number.
    if (!private_isn_ready) {
#ifdef KOS_USER_TCP_SERVER
        // A SYN to the server's listener: the worker delivered it only
        // because a seeded word was ready
        if (passive_isn_count) {
            const uint32_t value = passive_isn[--passive_isn_count];
            kos::kernel::entropy::Wipe(&passive_isn[passive_isn_count], sizeof(uint32_t));
            return value;
        }
#endif
        __builtin_trap();
    }
    const uint32_t value = private_isn;
    clear_private_isn();
    return value;
}
#endif
extern "C" uint32_t sys_now() { return tcp_now_ms; }
extern "C" void kos_lwip_assert(const char* message) {
    kos::console::Logger::LogKV("lwIP internal invariant", message);
    // This feature is opt-in. An invariant violation cannot safely resume.
    __builtin_trap();
}

namespace kos::net::tcp_ipv4 {
namespace {
using kos::console::Logger;
namespace smp = kos::arch::x86::smp;
constexpr unsigned mtu = 1500, depth = 8, batch = 4;
constexpr unsigned worker_ms = 10;
struct Packet {
    uint32_t generation;
    uint16_t len;
    uint8_t bytes[mtu];
};
Packet queue[depth];
smp::SpinLock lock;
unsigned head, tail, queued;
uint32_t dropped;
uint32_t owner_generation;
bool ingress;
struct QueueGuard {
    uint32_t flags = smp::SpinLockIrqSave(lock);
    ~QueueGuard() { smp::SpinUnlockIrqRestore(lock, flags); }
};
netif iface;
Link link{};
uint32_t last_arp_ms, last_hop;
bool requested;
uint32_t last_tick;
uint32_t fraction;
constexpr uint32_t arp_retry_ms = 250;
uint32_t host_word(const ip4_addr_t& ip) { return lwip_ntohl(ip4_addr_get_u32(&ip)); }
ip4_addr_t net_word(uint32_t ip) {
    ip4_addr_t address;
    ip4_addr_set_u32(&address, lwip_htonl(ip));
    return address;
}

// A client is owned exclusively by the TCP worker. No PCB or mutable
// buffer is visible to an application; #164 will broker its own handles.
#ifdef KOS_USER_NET_WEB
#ifdef KOS_USER_PORTCHECK
constexpr auto ProfileEndpoint = PortcheckEndpoint;
// The bounded TCP diagnostic, ipinfo's WHOIS (port 43 of a public address), which
// only the kernel's own launcher can open (WhoisExchange), and ipinfo's RDAP
// (port 443 of the servers its launcher chose, OpenMailboxIpinfo)
constexpr bool NormalPacket(const uint8_t* b, unsigned len, uint32_t local, uint32_t mask,
                            uint32_t gateway, bool outgoing) {
    return PortcheckPacket(b, len, local, mask, gateway, outgoing) ||
           WhoisPacket(b, len, local, mask, gateway, outgoing) ||
           RdapPacket(b, len, local, mask, gateway, outgoing) ||
           BrowserPacket(b, len, local, mask, gateway, outgoing);
}
constexpr auto ProfilePacket = NormalPacket;
#else
constexpr auto ProfileEndpoint = WebEndpoint;
constexpr auto ProfilePacket = WebPacket;
#endif
#endif
struct Client {
    enum class State { Idle, Connecting, Connected, Eof, Error };
    tcp_pcb* pcb{};
    State state{State::Idle};
    static constexpr unsigned capacity = 4096;
    static_assert(capacity >= TCP_WND, "one full receive window must fit");
    uint8_t rx[capacity];
    unsigned used{};
    uint32_t started_ms{};
#ifdef KOS_USER_PORTCHECK
    bool refused{};
#endif

    static err_t connected(void* arg, tcp_pcb*, err_t e) {
        auto& self = *static_cast<Client*>(arg);
        self.state = e == ERR_OK ? State::Connected : State::Error;
        return ERR_OK;
    }

    static void error(void* arg, [[maybe_unused]] err_t error_code) {
        auto& self = *static_cast<Client*>(arg);
#ifdef KOS_USER_PORTCHECK
        self.refused = self.state == State::Connecting && error_code == ERR_RST;
#endif
        self.pcb = nullptr; // lwIP already freed it.
        self.state = State::Error;
    }

    static err_t receive(void* arg, tcp_pcb*, pbuf* p, err_t e) {
        auto& self = *static_cast<Client*>(arg);
        if (!p) {
            self.state = e == ERR_OK ? State::Eof : State::Error;
            return ERR_OK;
        }
        // Refusing a pbuf leaves it with lwIP; acknowledge the bytes only
        // after the consumer drains them, not when this callback runs.
        if (p->tot_len > capacity - self.used) return ERR_MEM;
        const auto n = p->tot_len;
        if (e != ERR_OK || pbuf_copy_partial(p, self.rx + self.used, n, 0) != n) {
            self.state = State::Error;
            pbuf_free(p);
            return ERR_OK;
        }
        self.used += n;
        pbuf_free(p);
        return ERR_OK;
    }

    void callbacks(bool attach) {
        tcp_arg(pcb, attach ? this : nullptr);
        tcp_recv(pcb, attach ? receive : nullptr);
        tcp_err(pcb, attach ? error : nullptr);
    }

    bool connect(const ip_addr_t& peer, uint16_t port) {
#if defined(KOS_RING3_LOOPBACK_TEST) || defined(KOS_USER_TCP_SERVER)
        const bool local = ip4_addr_isloopback(ip_2_ip4(&peer));
#else
        constexpr bool local = false;
#endif
        if (pcb || (!link.ip && !local) || !port) return false;
#ifdef KOS_USER_PORTCHECK
        refused = false;
#endif
        used = 0;
        pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
        if (!pcb) return false;
#ifdef KOS_USER_NET_PRIVATE
        // Explicitly bind a fresh random ephemeral port. The 16384-port
        // power-of-two range permits a uniform mask; lwIP rejects collisions.
        // Collect the two independent words before emitting any TCP packet.
        bool bound = false;
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            uint32_t words[2]{};
            const auto seeded = kos::kernel::entropy::ReadSeed(
                reinterpret_cast<uint8_t*>(words), sizeof(words));
            if (seeded != KOS_SC_OK) {
                kos::kernel::entropy::Wipe(words, sizeof(words));
                break;
            }
            const auto result = tcp_bind(pcb, IP_ADDR_ANY,
                uint16_t(0xc000u | (words[0] & 0x3fffu)));
            if (result == ERR_OK) {
                private_isn = words[1];
                private_isn_ready = true;
                bound = true;
            }
            kos::kernel::entropy::Wipe(words, sizeof(words));
            if (bound || result != ERR_USE) break;
        }
        if (!bound) {
            // CLOSED PCB has not sent anything. No fallback to lwIP defaults.
            (void)tcp_close(pcb);
            pcb = nullptr;
            state = State::Error;
            return false;
        }
#endif
        callbacks(true);
        started_ms = tcp_now_ms;
        state = State::Connecting;
        const auto result = tcp_connect(pcb, &peer, port, connected);
#ifdef KOS_USER_NET_PRIVATE
        clear_private_isn(); // Also when tcp_connect failed before the hook.
#endif
        if (result == ERR_OK) return true;
        cancel();
        state = State::Error;
        return false;
    }

    unsigned write(const uint8_t* bytes, unsigned count, bool after_peer_fin = false) {
        if (!pcb || (state != State::Connected && !(after_peer_fin && state == State::Eof)) || !count)
            return 0;
        unsigned n = tcp_sndbuf(pcb);
        if (n > count) n = count;
        if (n > TCP_MSS) n = TCP_MSS;
        if (!n || tcp_write(pcb, bytes, n, TCP_WRITE_FLAG_COPY) != ERR_OK) return 0;
        (void)tcp_output(pcb);
        return n;
    }

    unsigned read(uint8_t* dst, unsigned count) {
        const auto n = count < used ? count : used;
        if (!n) return 0;
        memcpy(dst, rx, n);
        memmove(rx, rx + n, used - n);
        used -= n;
        if (pcb) tcp_recved(pcb, n);
        return n;
    }

    bool close() {
        if (!pcb || used || (state != State::Connected && state != State::Eof))
            return false;
        callbacks(false);
        if (tcp_close(pcb) != ERR_OK) {
            callbacks(true);
            return false;
        }
        pcb = nullptr; // lwIP owns any remaining FIN/TIME_WAIT.
        state = State::Idle;
        return true;
    }

    void cancel() {
        if (pcb) {
            callbacks(false);
            tcp_abort(pcb);
            pcb = nullptr;
        }
        used = 0;
        state = State::Idle;
    }

    void expire(uint32_t timeout_ms) {
        if (state == State::Connecting && tcp_now_ms - started_ms >= timeout_ms) {
            cancel();
            state = State::Error;
        }
    }
};

#ifdef KOS_TCP_LWIP_TEST
constexpr unsigned payload_size = 64 * 1024;
constexpr uint32_t fixture_ip = 0x0a000264u;
constexpr uint16_t fixture_port = 19000, cancel_port = 19002;
Packet delayed;
bool held_data, reordered_data;
uint32_t held_seq, held_since;
bool fin[2];
Client client;
unsigned round, sent, received, cleanup_round;
constexpr unsigned cleanup_rounds = MEMP_NUM_TCP_PCB + 2;
constexpr uint32_t window_hold_ms = 250;
bool initialized, done, failed, discarded_syn, retransmitted, discarded_cancel;
bool discarded_payload, retransmitted_payload;
uint32_t discarded_payload_seq;
bool window_full, window_released;
bool advertised_zero[2];
uint32_t start_ms, window_full_since;
#endif

#ifdef KOS_TCP_MAILBOX_TEST
using Mailbox = UserTcpMailbox;
using MailOp = Mailbox::Op;
constexpr uint32_t mailbox_ip = 0x0a000264u;
constexpr uint16_t mailbox_port = 19000;
constexpr uint16_t mailbox_timeout_port = 19002;
Mailbox mailbox;
smp::SpinLock mailbox_lock;
struct MailboxGuard {
    uint32_t flags = smp::SpinLockIrqSave(mailbox_lock);
    ~MailboxGuard() { smp::SpinUnlockIrqRestore(mailbox_lock, flags); }
};
struct MailSocket {
    Client client{};
    Mailbox::Job pending_connect{};
    Mailbox::Job pending_read{};
    uint32_t read_started_ms{};
    bool connecting{};
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
    uint32_t diagnostic_handle{};
#endif
};
MailSocket sockets[Mailbox::StreamSlots];
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
struct MailDiagnostic { uint32_t handle; kos_user_tcp_row_t row; };
MailDiagnostic mailbox_snapshot[Mailbox::Slots]{};
#endif

template <class Box>
void finish_in(Box& box, const UserTcpJob& job, const UserTcpReply& reply) {
    MailboxGuard guard;
    (void)box.finish(job, reply); // cancellation may invalidate a completion
}
void finish_mail(const Mailbox::Job& job, const Mailbox::Reply& reply) { finish_in(mailbox, job, reply); }

#ifdef KOS_TCP_PASSIVE_TEST
#ifdef KOS_RING3_LOOPBACK_TEST
constexpr uint32_t passive_peer = 0x7f000001u;
uint32_t passive_bind_ip() { return passive_peer; }
#else
constexpr uint32_t passive_peer = 0x0a000202u; // QEMU SLIRP local gateway only.
#ifdef KOS_RING3_PASSIVE_TEST
#ifdef KOS_USER_TCP_E1000
// An opt-in application image, not a general NIC listener. Only the
// existing isolated QEMU network configurations are eligible.
bool private_server_link(const Link& candidate) {
    return (candidate.ip == 0x0a00024du || candidate.ip == 0x0a00020fu) &&
        candidate.mask == 0xffffff00u && candidate.gateway == passive_peer;
}
uint32_t passive_bind_ip() {
    const auto candidate = ReadLink();
    return private_server_link(candidate) ? candidate.ip : 0;
}
#else
uint32_t passive_bind_ip() { return ReadLink().ip; }
#endif
#endif
#endif
constexpr uint16_t passive_port = FixturePassivePort;
tcp_pcb* passive_listener{};
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
uint32_t passive_diagnostic_handle{};
#endif
Mailbox::Job passive_accept{};
uint32_t passive_since{};

// Keep at most one established PCB waiting for accept. The PCB's own
// receive window bounds early data, so waiting needs no stream buffer
// and consumes no mailbox handle or slot.
constexpr uint32_t passive_backlog_timeout_ms = 3000;
struct PassiveWaiting {
    tcp_pcb* pcb{};
    uint32_t since{};
    bool eof{}, saw_data{};
};
PassiveWaiting passive_waiting;
unsigned passive_expired{}, passive_overflow{};

void drop_passive_waiting(bool reset) {
    auto* pcb = passive_waiting.pcb;
    passive_waiting = {};
    if (!pcb) return;
    tcp_arg(pcb, nullptr);
    tcp_recv(pcb, nullptr);
    tcp_err(pcb, nullptr);
    if (reset) tcp_abort(pcb);
    else tcp_abandon(pcb, 0);
}

void stop_passive(int32_t reason) {
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
    passive_diagnostic_handle = 0;
#endif
    if (passive_listener) {
        (void)tcp_close(passive_listener); // LISTEN has no queued sends.
        passive_listener = nullptr;
    }
    // A withdrawn interface must not send RST from a reassigned address.
    drop_passive_waiting(reason != KOS_SC_E_IO);
    if (passive_accept.handle) finish_mail(passive_accept, {reason});
    passive_accept = {};
}

void waiting_error(void*, err_t) {
    passive_waiting = {}; // lwIP owns the freed PCB and its pending receive data.
}

err_t waiting_receive(void*, tcp_pcb*, pbuf* data, err_t) {
    // An ERR_MEM result lets lwIP retain the pbuf and apply backpressure;
    // it will retry with the final callback once the worker adopts it.
    if (data) {
        if (!passive_waiting.saw_data) {
            passive_waiting.saw_data = true;
            Logger::Log("NET234 PASSIVE EARLY DATA");
        }
        return ERR_MEM;
    }
    passive_waiting.eof = true;
    return ERR_OK;
}

void adopt_passive_waiting() {
    if (!passive_waiting.pcb || !passive_accept.handle) return;
    unsigned slot = 0;
    uint32_t handle = 0;
    bool accepted;
    {
        MailboxGuard guard;
        accepted = mailbox.finish_accept(passive_accept, slot, handle);
    }
    if (!accepted) return;
    // The PCB never leaves the worker. Even immediate owner exit is
    // serviced after this attachment.
    auto& socket = sockets[slot];
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
    // The snapshot may carry this handle early, but the mailbox hides the
    // reserved child until its owner acknowledges the copied accept result.
    socket.diagnostic_handle = handle;
#endif
    auto& stream = socket.client;
    stream.pcb = passive_waiting.pcb;
    stream.used = 0;
    stream.state = passive_waiting.eof ? Client::State::Eof : Client::State::Connected;
    passive_waiting = {};
    passive_accept = {};
    stream.callbacks(true);
    if (stream.pcb->refused_data) (void)tcp_process_refused_data(stream.pcb);
}

err_t accept_passive(void*, tcp_pcb* pcb, err_t err) {
    if (!pcb) return ERR_VAL;
    if (err == ERR_OK && IP_IS_V4(&pcb->remote_ip) &&
        lwip_ntohl(ip4_addr_get_u32(ip_2_ip4(&pcb->remote_ip))) == passive_peer) {
        if (!passive_waiting.pcb) {
            passive_waiting = {pcb, tcp_now_ms, false, false};
            tcp_arg(pcb, nullptr);
            tcp_recv(pcb, waiting_receive);
            tcp_err(pcb, waiting_error);
            Logger::Log("NET234 PASSIVE QUEUED");
            return ERR_OK;
        }
        ++passive_overflow;
        Logger::Log("NET234 PASSIVE BACKLOG FULL");
    }
    tcp_abort(pcb);
    return ERR_ABRT;
}

int32_t open_passive(const Mailbox::Command& c) {
#ifdef KOS_RING3_LOOPBACK_TEST
    const auto bind_ip = passive_peer;
#else
    const auto bind_ip = link.ip;
#ifdef KOS_USER_TCP_E1000
    if (!private_server_link(link)) return KOS_SC_E_UNAVAILABLE;
#endif
#endif
    if (!bind_ip || c.ipv4 != bind_ip || c.port != passive_port) return KOS_SC_E_ACCESS;
    if (passive_listener) return KOS_SC_E_EXISTS;
    auto* pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) return KOS_SC_E_MEMORY;
    ip_addr_t address;
    IP_ADDR4(&address, c.ipv4 >> 24, (c.ipv4 >> 16) & 255, (c.ipv4 >> 8) & 255, c.ipv4 & 255);
    const auto bound = tcp_bind(pcb, &address, c.port);
    if (bound != ERR_OK) {
        tcp_abort(pcb);
        return bound == ERR_USE ? KOS_SC_E_EXISTS : KOS_SC_E_IO;
    }
    err_t error;
    passive_listener = tcp_listen_with_backlog_and_err(pcb, 1, &error);
    if (!passive_listener) {
        tcp_abort(pcb);
        return error == ERR_MEM ? KOS_SC_E_MEMORY : KOS_SC_E_IO;
    }
    tcp_accept(passive_listener, accept_passive);
    return KOS_SC_OK;
}
#endif

#ifdef KOS_TCP_PASSIVE_TEST
// Synthetic process-instance owners for the worker test only. Ring 3
// must use the scheduler's real owner and a separate capability gate.
#ifndef KOS_RING3_PASSIVE_TEST
void service_passive_fixture() {
    enum class Phase { Open, Listen, Timeout, Expire, Overflow, Accept, Read, Write, Confirm, Rebind, Cancel, Drained, Done };
    static Phase phase = Phase::Open;
    static uint32_t listener, stream, start;
    static unsigned offset;
    constexpr uint32_t owner = 101, next_owner = 102;
    const auto fail = [&]() {
        ReleaseMailboxOwner(owner);
        ReleaseMailboxOwner(next_owner);
        Logger::Log("NET234 PASSIVE FAIL");
        phase = Phase::Done;
    };
    if (phase == Phase::Done || !link.ip) return;
    if (phase == Phase::Open) start = tcp_now_ms;
    if (tcp_now_ms - start > 24000u) { fail(); return; }

    Mailbox::Command cmd{};
    Mailbox::Reply reply{};
    uint32_t ticket{};
    auto open = [&](uint32_t who) {
        MailboxGuard guard;
        Mailbox::Command listen{};
        listen.op = MailOp::Listen;
        listen.ipv4 = link.ip;
        listen.port = passive_port;
        return mailbox.open(who, listen);
    };
    auto poll = [&](uint32_t who, uint32_t handle) {
        if (!PeekMailbox(who, handle, reply, ticket)) return false;
        if (!AcknowledgeMailbox(who, handle, ticket)) fail();
        return phase != Phase::Done;
    };
    auto accept = [&](uint32_t who, uint16_t ms) {
        cmd.op = MailOp::Accept;
        cmd.timeout_ms = ms;
        return SubmitMailbox(who, listener, cmd);
    };
    switch (phase) {
    case Phase::Open:
        listener = open(owner);
        if (!listener || open(next_owner) || CancelMailbox(next_owner, listener)) { fail(); return; }
        phase = Phase::Listen;
        break;
    case Phase::Listen:
        if (!poll(owner, listener)) return;
        if (reply.result || !accept(owner, 200)) { fail(); return; }
        phase = Phase::Timeout;
        break;
    case Phase::Timeout:
        if (!poll(owner, listener)) return;
        if (reply.result != KOS_SC_E_TIMEOUT) { fail(); return; }
        Logger::Log("NET234 PASSIVE READY");
        phase = Phase::Expire;
        break;
    case Phase::Expire:
        if (!passive_expired) return;
        phase = Phase::Overflow;
        break;
    case Phase::Overflow:
        if (!passive_overflow) return;
        if (!passive_waiting.pcb || !passive_waiting.saw_data || !accept(owner, 5000)) { fail(); return; }
        phase = Phase::Accept;
        break;
    case Phase::Accept:
        if (!poll(owner, listener)) return;
        if (reply.result <= 0) { fail(); return; }
        stream = uint32_t(reply.result);
        cmd.op = MailOp::Read;
        cmd.count = 4;
        if (SubmitMailbox(next_owner, stream, cmd) || CancelMailbox(next_owner, stream) ||
            !SubmitMailbox(owner, stream, cmd)) { fail(); return; }
        phase = Phase::Read;
        break;
    case Phase::Read:
        if (!poll(owner, stream)) return;
        if (reply.result != KOS_SC_E_AGAIN) {
            if (reply.result <= 0 || reply.count > 4u - offset) { fail(); return; }
            for (unsigned j = 0; j < reply.count; ++j)
                if (reply.bytes[j] != 40u + offset + j) { fail(); return; }
            offset += reply.count;
        }
        if (offset == 4) {
            offset = 0;
            phase = Phase::Write;
            cmd.op = MailOp::Write;
            cmd.count = 4;
            for (unsigned j = 0; j < cmd.count; ++j) cmd.bytes[j] = uint8_t(90u + j);
        } else {
            cmd.op = MailOp::Read;
            cmd.count = uint16_t(4u - offset);
        }
        if (!SubmitMailbox(owner, stream, cmd)) fail();
        break;
    case Phase::Write:
        if (!poll(owner, stream)) return;
        if (reply.result != KOS_SC_E_AGAIN) {
            if (reply.result <= 0 || unsigned(reply.result) > 4u - offset) { fail(); return; }
            offset += unsigned(reply.result);
        }
        if (offset == 4) {
            phase = Phase::Confirm;
            cmd.op = MailOp::Read;
            cmd.count = 1;
        } else {
            cmd.op = MailOp::Write;
            cmd.count = uint16_t(4u - offset);
            for (unsigned j = 0; j < cmd.count; ++j) cmd.bytes[j] = uint8_t(90u + offset + j);
        }
        if (!SubmitMailbox(owner, stream, cmd)) fail();
        break;
    case Phase::Confirm:
        if (!poll(owner, stream)) return;
        if (reply.result == KOS_SC_E_AGAIN) {
            cmd.op = MailOp::Read;
            cmd.count = 1;
            if (!SubmitMailbox(owner, stream, cmd)) fail();
            return;
        }
        if (reply.result != 1 || reply.count != 1 || reply.bytes[0] != 88 || !passive_waiting.pcb) {
            fail(); return;
        }
        ReleaseMailboxOwner(owner);
        if (CancelMailbox(owner, stream) || open(next_owner)) { fail(); return; }
        phase = Phase::Rebind;
        break;
    case Phase::Rebind:
        if (passive_listener || passive_waiting.pcb) return;
        listener = open(next_owner);
        if (!listener) { fail(); return; }
        phase = Phase::Cancel;
        break;
    case Phase::Cancel:
        if (!passive_accept.handle) {
            if (!poll(next_owner, listener)) return;
            if (reply.result || !accept(next_owner, 5000)) fail();
            return;
        }
        if (!CancelMailbox(next_owner, listener) || CancelMailbox(next_owner, listener)) {
            fail(); return;
        }
        phase = Phase::Drained;
        break;
    case Phase::Drained:
        if (passive_listener || passive_accept.handle || passive_waiting.pcb) return;
        Logger::Log("NET234 PASSIVE PASS");
        phase = Phase::Done;
        break;
    case Phase::Done: break;
    }
}
#endif
#endif

#if defined(KOS_RING3_LOOPBACK_TEST) && !defined(KOS_RING3_LOOPBACK_PAIR_TEST)
// Reference peer uses the same worker but no mailbox handles. It begins
// only after the actual Ring 3 server submits accept; no NIC is involved.
void service_loopback_peer() {
    enum class Phase { Idle, Connecting, Reading, Sending, WaitClose, Failed };
    static Client peer;
    static Phase phase = Phase::Idle;
    static uint32_t started;
    const auto fail = [&]() {
        peer.cancel();
        phase = Phase::Failed;
        Logger::Log("NET234 LOOPBACK FAIL");
    };
    if (phase == Phase::Failed) return;
    if (phase != Phase::Idle && tcp_now_ms - started >= 8000) {
        fail();
        return;
    }
    const uint8_t question = 'Q', finish = 'S';
    uint8_t answer{};
    switch (phase) {
    case Phase::Idle: {
        if (!passive_accept.handle || !passive_listener) return;
        ip_addr_t address;
        IP_ADDR4(&address, 127, 0, 0, 1);
        if (!peer.connect(address, passive_port)) { fail(); return; }
        started = tcp_now_ms;
        phase = Phase::Connecting;
        break;
    }
    case Phase::Connecting:
        if (peer.state == Client::State::Connecting) return;
        if (peer.state != Client::State::Connected) { fail(); return; }
        if (peer.write(&question, 1)) phase = Phase::Reading;
        break;
    case Phase::Reading:
        if (peer.state != Client::State::Connected) { fail(); return; }
        if (!peer.read(&answer, 1)) return;
        if (answer != 'R' || peer.used) { fail(); return; }
        phase = Phase::Sending;
        break;
    case Phase::Sending:
        if (peer.state != Client::State::Connected) { fail(); return; }
        if (peer.write(&finish, 1)) phase = Phase::WaitClose;
        break;
    case Phase::WaitClose:
        if (peer.used) { fail(); return; }
        if (peer.state == Client::State::Error && !passive_listener) {
            peer.cancel();
            phase = Phase::Idle;
            Logger::Log("NET234 LOOPBACK EXCHANGE AND RELEASE PASS");
        }
        break;
    case Phase::Failed: break;
    }
}
#endif

Mailbox::Reply read_mail_stream(Client& client, uint16_t count) {
    Mailbox::Reply reply{};
    if (client.state == Client::State::Error) {
        reply.result = KOS_SC_E_IO;
    } else {
        reply.count = client.read(reply.bytes, count);
        reply.result = reply.count || client.state == Client::State::Eof
            ? int32_t(reply.count) : KOS_SC_E_AGAIN;
    }
    return reply;
}

// One stream slot of a mailbox: its queued operation, a pending read and a
// pending connect. `allow_connect` is the mailbox's endpoint policy; it
// also fills in the lwIP peer address.
template <class Box, class ConnectPolicy>
void service_stream(Box& box, MailSocket& socket, unsigned i, ConnectPolicy&& allow_connect) {
    auto& client = socket.client;
    UserTcpJob job{};
    bool have_job;
    {
        MailboxGuard guard;
        have_job = box.take(i, job);
    }
    // Every lwIP call below runs only in the worker and without mailbox_lock.
    if (have_job) {
        UserTcpReply reply{};
        const auto& c = job.command;
        switch (c.op) {
        case MailOp::Abort:
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
            socket.diagnostic_handle = 0;
#endif
            client.cancel();
            socket.connecting = false;
            socket.pending_connect = {};
            socket.pending_read = {};
            break;
        case MailOp::Connect: {
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
            socket.diagnostic_handle = job.handle;
#endif
            ip_addr_t peer;
            const bool allowed = allow_connect(c, peer);
            if (allowed && client.connect(peer, c.port)) {
                socket.pending_connect = job;
                socket.connecting = true;
                return;
            }
            reply.result = KOS_SC_E_UNAVAILABLE;
            break;
        }
        case MailOp::Read:
            reply = read_mail_stream(client, c.count);
            if (reply.result == KOS_SC_E_AGAIN && c.timeout_ms) {
                socket.pending_read = job;
                socket.read_started_ms = tcp_now_ms;
                return;
            }
            break;
        case MailOp::Write:
            reply.result = client.write(c.bytes, c.count);
            if (!reply.result)
                reply.result = client.state == Client::State::Connected
                    ? KOS_SC_E_AGAIN : KOS_SC_E_IO;
            break;
        case MailOp::Listen: case MailOp::Accept:
            reply.result = KOS_SC_E_OPERATION;
            break;
        case MailOp::Close:
            reply.result = client.close() ? KOS_SC_OK :
                client.state == Client::State::Error ? KOS_SC_E_IO : KOS_SC_E_AGAIN;
            break;
        }
        finish_in(box, job, reply);
    }
    if (socket.pending_read.handle) {
        const auto& read = socket.pending_read;
        UserTcpReply reply{};
        // Check expiry before consuming later data; a timeout leaves the
        // stream open and those bytes available to the next read.
        if (tcp_now_ms - socket.read_started_ms >= read.command.timeout_ms)
            reply.result = KOS_SC_E_TIMEOUT;
        else
            reply = read_mail_stream(client, read.command.count);
        if (reply.result != KOS_SC_E_AGAIN) {
            finish_in(box, read, reply);
            socket.pending_read = {};
        }
    }
    if (!socket.connecting) return;
    const auto& connect = socket.pending_connect;
    UserTcpReply reply{};
    if (client.state == Client::State::Connecting) {
        if (tcp_now_ms - client.started_ms < connect.command.timeout_ms) return;
        client.cancel();
        reply.result = KOS_SC_E_TIMEOUT;
    } else if (client.state != Client::State::Connected) {
#ifdef KOS_USER_PORTCHECK
        reply.result = client.refused ? KOS_SC_E_CONNREFUSED : KOS_SC_E_IO;
        client.cancel();
#else
        client.cancel();
        reply.result = KOS_SC_E_IO;
#endif
    }
    finish_in(box, connect, reply);
    socket.pending_connect = {};
    socket.connecting = false;
}

#ifdef KOS_USER_TCP_SERVER
// The web server's listener (#615): the verified image with the
// TcpWebServer role, in the normal image. Its own mailbox, so the server's
// streams never take the browser's or Portcheck's slots; the same lock.
namespace server_policy = kos::net::tcp_server;
using ServerMailbox = BasicUserTcpMailbox<server_policy::StreamSlots>;
ServerMailbox server_mailbox;
MailSocket server_sockets[ServerMailbox::StreamSlots];
struct ServerListener {
    tcp_pcb* pcb{};
    server_policy::Scope scope{};
    uint16_t port{};
    UserTcpJob accept{};
    uint32_t accept_since{};
};
ServerListener server_listener;
// The port of the last LAN/all listener, for the packet filter: its
// accepted streams may finish after the listener closes. Zero until one
// opens; cleared when the interface changes.
uint16_t server_lan_port{};
// Established connections waiting for ACCEPT. lwIP keeps their early data
// (the receive window bounds it) until the worker adopts them.
struct ServerWaiting {
    tcp_pcb* pcb{};
    uint32_t since{};
    bool eof{};
};
ServerWaiting server_waiting[server_policy::Backlog];

void drop_server_waiting(ServerWaiting& waiting, bool reset) {
    auto* pcb = waiting.pcb;
    waiting = {};
    if (!pcb) return;
    tcp_arg(pcb, nullptr);
    tcp_recv(pcb, nullptr);
    tcp_err(pcb, nullptr);
    if (reset) tcp_abort(pcb);
    else tcp_abandon(pcb, 0);
}

void stop_server_listener(int32_t reason) {
    if (server_listener.pcb) {
        (void)tcp_close(server_listener.pcb); // LISTEN has no queued sends.
        server_listener.pcb = nullptr;
    }
    // A withdrawn interface must not send RST from a reassigned address.
    for (auto& waiting : server_waiting) drop_server_waiting(waiting, reason != KOS_SC_E_IO);
    if (server_listener.accept.handle) finish_in(server_mailbox, server_listener.accept, {reason});
    server_listener = {};
}

void server_waiting_error(void* arg, err_t) {
    *static_cast<ServerWaiting*>(arg) = {}; // lwIP already freed the PCB.
}

err_t server_waiting_receive(void* arg, tcp_pcb*, pbuf* data, err_t) {
    // ERR_MEM leaves the pbuf with lwIP, which retries once adopted.
    if (data) return ERR_MEM;
    static_cast<ServerWaiting*>(arg)->eof = true;
    return ERR_OK;
}

err_t accept_server(void*, tcp_pcb* pcb, err_t err) {
    if (!pcb) return ERR_VAL;
    if (err == ERR_OK && server_listener.pcb && IP_IS_V4(&pcb->remote_ip) &&
        server_policy::PeerAllowed(server_listener.scope, host_word(*ip_2_ip4(&pcb->remote_ip)),
                                   link.ip, link.mask)) {
        for (auto& waiting : server_waiting) {
            if (waiting.pcb) continue;
            waiting = {pcb, tcp_now_ms, false};
            tcp_arg(pcb, &waiting);
            tcp_recv(pcb, server_waiting_receive);
            tcp_err(pcb, server_waiting_error);
            return ERR_OK;
        }
    }
    // Backlog full, or a peer outside the listener's scope
    tcp_abort(pcb);
    return ERR_ABRT;
}

int32_t open_server_listener(const UserTcpCommand& c) {
    if (server_listener.pcb) return KOS_SC_E_EXISTS;
    // Check again against the live interface: it may have changed since
    // the syscall side authorized the request.
    server_policy::Scope scope{};
    const uint32_t address = c.any_address ? server_policy::AnyAddress : c.ipv4;
    const auto allowed = server_policy::AuthorizeListen(address, c.port, 0, link.ip, scope);
    if (allowed != KOS_SC_OK) return allowed;
    // Every accepted connection needs a seeded initial sequence number
    if (!refill_passive_isn()) return KOS_SC_E_UNAVAILABLE;
    auto* pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) return KOS_SC_E_MEMORY;
    ip_addr_t bind_ip;
    IP_ADDR4(&bind_ip, address >> 24, (address >> 16) & 255, (address >> 8) & 255, address & 255);
    // A restart binds again while the connections this listener closed
    // first finish their TIME_WAIT; accepted PCBs inherit the option
    ip_set_option(pcb, SOF_REUSEADDR);
    const auto bound = tcp_bind(pcb, &bind_ip, c.port);
    if (bound != ERR_OK) {
        tcp_abort(pcb);
        return bound == ERR_USE ? KOS_SC_E_EXISTS : KOS_SC_E_IO;
    }
    err_t error;
    auto* listening = tcp_listen_with_backlog_and_err(pcb, server_policy::Backlog, &error);
    if (!listening) {
        tcp_abort(pcb);
        return error == ERR_MEM ? KOS_SC_E_MEMORY : error == ERR_USE ? KOS_SC_E_EXISTS : KOS_SC_E_IO;
    }
    tcp_accept(listening, accept_server);
    server_listener.pcb = listening;
    server_listener.scope = scope;
    server_listener.port = c.port;
    if (scope != server_policy::Scope::Loopback) server_lan_port = c.port;
    return KOS_SC_OK;
}

void adopt_server_waiting() {
    if (!server_listener.accept.handle) return;
    // The oldest waiting connection first
    ServerWaiting* next = nullptr;
    for (auto& waiting : server_waiting)
        if (waiting.pcb && (!next || int32_t(waiting.since - next->since) < 0)) next = &waiting;
    if (!next) return;
    unsigned slot = 0;
    uint32_t handle = 0;
    bool accepted;
    {
        MailboxGuard guard;
        accepted = server_mailbox.finish_accept(server_listener.accept, slot, handle);
    }
    if (!accepted) return; // no free stream slot: the connection keeps waiting
    auto& stream = server_sockets[slot].client;
    stream.pcb = next->pcb;
    stream.used = 0;
    stream.state = next->eof ? Client::State::Eof : Client::State::Connected;
    *next = {};
    server_listener.accept = {};
    stream.callbacks(true);
    if (stream.pcb->refused_data) (void)tcp_process_refused_data(stream.pcb);
}

void service_server_mailbox() {
    for (auto& waiting : server_waiting)
        if (waiting.pcb && tcp_now_ms - waiting.since >= server_policy::BacklogTimeoutMs)
            drop_server_waiting(waiting, true);
    auto& accept = server_listener.accept;
    if (accept.handle && tcp_now_ms - server_listener.accept_since >= accept.command.timeout_ms) {
        finish_in(server_mailbox, accept, {KOS_SC_E_TIMEOUT});
        accept = {};
    }
    UserTcpJob job{};
    bool have_job;
    {
        MailboxGuard guard;
        have_job = server_mailbox.take(ServerMailbox::StreamSlots, job);
    }
    if (have_job) {
        UserTcpReply reply{};
        const auto& c = job.command;
        bool pending = false;
        switch (c.op) {
        case MailOp::Listen:
            reply.result = open_server_listener(c);
            break;
        case MailOp::Accept:
            if (server_listener.pcb) {
                accept = job;
                server_listener.accept_since = tcp_now_ms;
                pending = true;
            } else {
                reply.result = KOS_SC_E_UNAVAILABLE;
            }
            break;
        case MailOp::Close: case MailOp::Abort:
            stop_server_listener(KOS_SC_E_CANCELLED);
            break;
        default:
            reply.result = KOS_SC_E_OPERATION;
            break;
        }
        if (!pending) finish_in(server_mailbox, job, reply);
    }
    adopt_server_waiting();
    for (unsigned i = 0; i < ServerMailbox::StreamSlots; ++i)
        service_stream(server_mailbox, server_sockets[i], i, [](const UserTcpCommand& c, ip_addr_t& peer) {
            IP_ADDR4(&peer, 127, 0, 0, 1);
            return server_policy::ConnectAllowed(c.ipv4, c.port, server_listener.pcb != nullptr,
                                                 server_listener.scope, server_listener.port);
        });
}
#endif

void service_mailboxes() {
#ifdef KOS_TCP_PASSIVE_TEST
    if (passive_waiting.pcb && tcp_now_ms - passive_waiting.since >= passive_backlog_timeout_ms) {
        drop_passive_waiting(true);
        ++passive_expired;
        Logger::Log("NET234 PASSIVE BACKLOG EXPIRED");
    }
    if (passive_accept.handle &&
        tcp_now_ms - passive_since >= passive_accept.command.timeout_ms) {
        finish_mail(passive_accept, {KOS_SC_E_TIMEOUT});
        passive_accept = {};
    }
    Mailbox::Job passive_job{};
    bool have_passive_job;
    {
        MailboxGuard guard;
        have_passive_job = mailbox.take(Mailbox::StreamSlots, passive_job);
    }
    if (have_passive_job) {
        Mailbox::Reply reply{};
        const auto& c = passive_job.command;
        switch (c.op) {
        case MailOp::Listen:
            reply.result = open_passive(c);
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
            if (reply.result == KOS_SC_OK) passive_diagnostic_handle = passive_job.handle;
#endif
            break;
        case MailOp::Accept:
            if (passive_listener) {
                passive_accept = passive_job;
                passive_since = tcp_now_ms;
#ifdef KOS_RING3_PASSIVE_TEST
                Logger::Log("NET234 RING3 ACCEPT READY");
#endif
                break;
            }
            reply.result = KOS_SC_E_UNAVAILABLE;
            break;
        case MailOp::Close: case MailOp::Abort:
            stop_passive(KOS_SC_E_CANCELLED);
            break;
        default:
            reply.result = KOS_SC_E_OPERATION;
            break;
        }
        if (c.op != MailOp::Accept || reply.result)
            finish_mail(passive_job, reply);
    }
    adopt_passive_waiting();
#endif
    for (unsigned i = 0; i < Mailbox::StreamSlots; ++i)
        service_stream(mailbox, sockets[i], i, [](const Mailbox::Command& c, ip_addr_t& peer) {
#ifdef KOS_RING3_LOOPBACK_PAIR_TEST
            IP_ADDR4(&peer, 127, 0, 0, 1);
            const bool allowed = c.ipv4 == passive_peer && c.port == passive_port;
#elif defined(KOS_USER_NET_WEB)
            IP_ADDR4(&peer, c.ipv4 >> 24, (c.ipv4 >> 16) & 255,
                     (c.ipv4 >> 8) & 255, c.ipv4 & 255);
#ifdef KOS_USER_PORTCHECK
            const bool allowed = c.kernel_whois
                ? WhoisEndpoint(c.ipv4, c.port, link.ip, link.mask, link.gateway)
                : c.ipinfo_rdap ? RdapEndpoint(c.ipv4, c.port, link.ip, link.mask, link.gateway)
                : c.browser ? BrowserEndpoint(c.ipv4, c.port, link.ip, link.mask, link.gateway)
                : ProfileEndpoint(c.ipv4, c.port, link.ip, link.mask, link.gateway);
#else
            const bool allowed = !c.kernel_whois && !c.ipinfo_rdap && !c.browser &&
                ProfileEndpoint(c.ipv4, c.port, link.ip, link.mask, link.gateway);
#endif
#else
            IP_ADDR4(&peer, 10, 0, 2, 100);
#ifdef KOS_USER_TCP_CLIENT
            const bool allowed = PrivateClientEndpoint(c.ipv4, c.port) &&
                PrivateClientLink(link.ip, link.mask, link.gateway);
#else
            const bool allowed = c.ipv4 == mailbox_ip && c.port >= mailbox_port &&
                c.port <= mailbox_timeout_port;
#endif
#endif
            return allowed;
        });
#ifdef KOS_USER_TCP_SERVER
    service_server_mailbox();
#endif
}

#if !defined(KOS_RING3_TCP_TEST) && !defined(KOS_TCP_PASSIVE_TEST)
// These owners belong to the in-kernel fixture only. It exercises the real
// transport without granting any process access or exposing syscalls.
void service_mailbox_fixture() {
    enum class Phase : uint8_t { Connect, Write, Read, Close, Done };
    struct Flow { uint32_t handle; Phase phase; unsigned offset; bool submitted; };
    static Flow flows[2]{};
    static uint32_t started, timeout_handle, abandoned;
    static bool initialized, done, failed, timed_out;
    if (done || failed || !link.ip) return;
    if (!initialized) { initialized = true; started = tcp_now_ms; }
    auto fail = [&]() {
        ReleaseMailboxOwner(101);
        ReleaseMailboxOwner(102);
        Logger::Log("TCP MAILBOX WORKER FAIL");
        failed = true;
    };
    if (tcp_now_ms - started > 20000u) { fail(); return; }
    if (!flows[0].handle && !flows[1].handle) {
        flows[0].handle = OpenMailboxPeer(101, 0, 5000);
        flows[1].handle = OpenMailboxPeer(102, 1, 5000);
        if (!flows[0].handle || !flows[1].handle ||
            flows[0].handle == flows[1].handle ||
            CancelMailbox(102, flows[0].handle) || OpenMailboxPeer(103, 0, 5000))
            fail();
        return;
    }
    for (unsigned i = 0; i < 2; ++i) {
        auto& f = flows[i];
        const uint32_t owner = 101 + i;
        if (f.phase == Phase::Done) continue;
        if (f.phase != Phase::Connect && !f.submitted) {
            Mailbox::Command cmd{};
            cmd.op = f.phase == Phase::Write ? MailOp::Write :
                f.phase == Phase::Read ? MailOp::Read : MailOp::Close;
            if (f.phase != Phase::Close) cmd.count = uint16_t(4u - f.offset);
            if (f.phase == Phase::Write)
                for (unsigned j = 0; j < cmd.count; ++j)
                    cmd.bytes[j] = uint8_t(16u*i + f.offset + j + 1u);
            if (!SubmitMailbox(owner, f.handle, cmd)) { fail(); return; }
            f.submitted = true;
            continue;
        }
        Mailbox::Reply reply{};
        uint32_t ticket{};
        if (!PeekMailbox(owner, f.handle, reply, ticket)) continue;
        if (PeekMailbox(103, f.handle, reply, ticket) ||
            !AcknowledgeMailbox(owner, f.handle, ticket)) { fail(); return; }
        f.submitted = false;
        if (f.phase == Phase::Connect && reply.result == KOS_SC_OK) {
            f.phase = Phase::Write;
        } else if (reply.result == KOS_SC_E_AGAIN && f.phase != Phase::Connect) {
            continue;
        } else if ((f.phase == Phase::Write || f.phase == Phase::Read) &&
                   reply.result > 0 && unsigned(reply.result) <= 4u - f.offset) {
            if (f.phase == Phase::Read) {
                if (reply.count != reply.result) { fail(); return; }
                for (unsigned j = 0; j < reply.count; ++j)
                    if (reply.bytes[j] != uint8_t(121u + 16u*i + f.offset + j)) {
                        fail(); return;
                    }
            }
            f.offset += unsigned(reply.result);
            if (f.offset == 4) {
                f.phase = f.phase == Phase::Write ? Phase::Read : Phase::Close;
                f.offset = 0;
            }
        } else if (f.phase == Phase::Close && reply.result == KOS_SC_OK) {
            f.phase = Phase::Done;
        } else { fail(); return; }
    }
    if (flows[0].phase != Phase::Done || flows[1].phase != Phase::Done) return;
    if (!abandoned) {
        abandoned = OpenMailboxPeer(101, 2, 5000);
        return;
    }
    if (!timeout_handle) {
        ReleaseMailboxOwner(101);
        timeout_handle = OpenMailboxPeer(102, 2, 300);
        if (!timeout_handle || timeout_handle == abandoned) fail();
        return;
    }
    if (!timed_out) {
        Mailbox::Reply reply{};
        uint32_t ticket{};
        if (!PeekMailbox(102, timeout_handle, reply, ticket)) return;
        if (reply.result != KOS_SC_E_TIMEOUT ||
            !AcknowledgeMailbox(102, timeout_handle, ticket)) { fail(); return; }
        timed_out = true;
        return;
    }
    const auto fresh = OpenMailboxPeer(101, 2, 5000);
    if (!fresh || fresh == abandoned || CancelMailbox(101, abandoned) ||
        !CancelMailbox(101, fresh)) { fail(); return; }
    Logger::Log("TCP MAILBOX WORKER PASS");
    done = true;
}
#endif
#endif

#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
void publish_mailbox_inventory() {
    MailDiagnostic next[Mailbox::Slots]{};
    for (unsigned i = 0; i < Mailbox::StreamSlots; ++i) {
        const auto& socket = sockets[i];
        const auto* pcb = socket.client.pcb;
        if (!pcb || !socket.diagnostic_handle ||
            (pcb->state != ESTABLISHED && pcb->state != CLOSE_WAIT)) continue;
        const auto send_room = uint32_t(tcp_sndbuf(pcb));
        next[i] = {socket.diagnostic_handle, {
            pcb->state == ESTABLISHED ? KOS_TCP_ESTABLISHED : KOS_TCP_CLOSE_WAIT,
            host_word(*ip_2_ip4(&pcb->local_ip)), host_word(*ip_2_ip4(&pcb->remote_ip)),
            pcb->local_port, pcb->remote_port, socket.client.used,
            send_room <= TCP_SND_BUF ? uint32_t(TCP_SND_BUF) - send_room : 0u}};
    }
#ifdef KOS_TCP_PASSIVE_TEST
    if (passive_listener && passive_diagnostic_handle) {
        const auto* pcb = reinterpret_cast<const tcp_pcb_listen*>(passive_listener);
        next[Mailbox::StreamSlots] = {passive_diagnostic_handle, {KOS_TCP_LISTENING,
            host_word(*ip_2_ip4(&pcb->local_ip)), 0, pcb->local_port, 0, 0, 0}};
    }
#endif
    MailboxGuard guard;
    for (unsigned i = 0; i < Mailbox::Slots; ++i) mailbox_snapshot[i] = next[i];
}
void clear_mailbox_inventory() {
    MailboxGuard guard;
    for (auto& row : mailbox_snapshot) row = {};
}
#endif

#ifdef KOS_TCP_SERVER_TEST
constexpr uint16_t server_port = 19010;
constexpr uint32_t server_peer = 0x0a000202u; // QEMU SLIRP local gateway only.
constexpr unsigned server_max_sessions = 2;
constexpr uint32_t server_idle_ms = 10000;
// Allow the bounded 64 KiB integration transfer plus the FIN probe.
// This is a byte counter, not a buffer size; storage remains fixed.
constexpr uint32_t server_payload_cap = 72 * 1024;
struct EchoSession {
    Client connection{};
    uint8_t pending[256]{};
    unsigned offset{}, size{}, accepted_bytes{};
    uint32_t progress{};
    bool occupied{};
};
EchoSession echoes[server_max_sessions];
tcp_pcb* listener{};
bool server_attempted{};
#ifdef KOS_TCP_SS_TEST
TcpInventory inventory;
smp::SpinLock inventory_lock;
struct InventoryGuard {
    uint32_t flags = smp::SpinLockIrqSave(inventory_lock);
    ~InventoryGuard() { smp::SpinUnlockIrqRestore(inventory_lock, flags); }
};

void publish_server_inventory() {
    TcpInventory next;
    if (listener) {
        const auto* passive = reinterpret_cast<const tcp_pcb_listen*>(listener);
        (void)next.add(TcpInventory::Kernel, {KOS_TCP_LISTENING,
            host_word(*ip_2_ip4(&passive->local_ip)), 0, passive->local_port, 0, 0, 0});
    }
    for (const auto& echo : echoes) {
        const auto* pcb = echo.connection.pcb;
        if (!echo.occupied || !pcb || (pcb->state != ESTABLISHED && pcb->state != CLOSE_WAIT)) continue;
        const auto send_room = uint32_t(tcp_sndbuf(pcb));
        (void)next.add(TcpInventory::Kernel, {
            pcb->state == ESTABLISHED ? KOS_TCP_ESTABLISHED : KOS_TCP_CLOSE_WAIT,
            host_word(*ip_2_ip4(&pcb->local_ip)), host_word(*ip_2_ip4(&pcb->remote_ip)),
            pcb->local_port, pcb->remote_port, echo.connection.used + (echo.size - echo.offset),
            send_room <= TCP_SND_BUF ? uint32_t(TCP_SND_BUF) - send_room : 0u});
    }
    InventoryGuard guard;
    inventory = next;
}
#endif

void release_echo(EchoSession& s, bool abort) {
    if (abort && s.connection.pcb) {
        // With a revoked interface do not send a RST from a reassigned IP.
        s.connection.callbacks(false);
        tcp_abandon(s.connection.pcb, 0);
        s.connection.pcb = nullptr;
    }
    s.connection.used = 0;
    s.connection.state = Client::State::Idle;
    s.offset = s.size = s.accepted_bytes = 0;
    s.occupied = false;
}

void stop_server() {
    if (listener) {
        (void)tcp_close(listener); // LISTEN holds no unacknowledged data.
        listener = nullptr;
    }
    for (auto& s : echoes) release_echo(s, true);
#ifdef KOS_TCP_SS_TEST
    {
        InventoryGuard guard;
        inventory.clear();
    }
#endif
    server_attempted = false;
}

err_t accept_echo(void*, tcp_pcb* pcb, err_t err) {
    if (!pcb) return ERR_VAL;
    if (err == ERR_OK && IP_IS_V4(&pcb->remote_ip) &&
        host_word(*ip_2_ip4(&pcb->remote_ip)) == server_peer) {
        for (auto& s : echoes) {
            if (s.occupied) continue;
            s.connection.pcb = pcb;
            s.connection.state = Client::State::Connected;
            s.connection.callbacks(true);
            s.occupied = true;
            s.progress = tcp_now_ms;
            Logger::Log("NET234 TCP ACCEPT");
            return ERR_OK;
        }
    }
    // Returning ERR_ABRT is required after freeing a PCB in this callback.
    tcp_abort(pcb);
    Logger::Log("NET234 TCP REJECTED");
    return ERR_ABRT;
}

tcp_pcb* listen_echo(const ip_addr_t& bind_ip) {
    auto* pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) return nullptr;
    if (tcp_bind(pcb, &bind_ip, server_port) != ERR_OK) {
        tcp_abort(pcb);
        return nullptr;
    }
    err_t error;
    auto* listening = tcp_listen_with_backlog_and_err(pcb, server_max_sessions, &error);
    if (!listening) {
        tcp_abort(pcb);
        return nullptr;
    }
    tcp_accept(listening, accept_echo);
    return listening;
}

void service_server() {
    if (!link.ip) return;
    if (!server_attempted) {
        server_attempted = true;
        ip_addr_t bind_ip;
        IP_ADDR4(&bind_ip, link.ip >> 24, (link.ip >> 16) & 255,
                 (link.ip >> 8) & 255, link.ip & 255);
        listener = listen_echo(bind_ip);
        if (!listener) { Logger::Log("NET234 TCP SERVER FAIL"); return; }
        auto* duplicate = tcp_new_ip_type(IPADDR_TYPE_V4);
        const auto duplicate_status = duplicate ? tcp_bind(duplicate, &bind_ip, server_port) : ERR_MEM;
        if (duplicate) tcp_abort(duplicate);
        if (duplicate_status != ERR_USE) {
            stop_server();
            server_attempted = true;
            Logger::Log("NET234 TCP SERVER FAIL");
            return;
        }
        Logger::Log("NET234 TCP BIND IN USE");
        // Verify that closing the passive endpoint frees the exact bind.
        (void)tcp_close(listener);
        listener = listen_echo(bind_ip);
        if (!listener) { Logger::Log("NET234 TCP SERVER FAIL"); return; }
        Logger::Log("NET234 TCP SERVER READY");
    }
    for (auto& s : echoes) {
        if (!s.occupied) continue;
        auto& connection = s.connection;
        if (connection.state == Client::State::Error ||
            tcp_now_ms - s.progress >= server_idle_ms ||
            connection.used > server_payload_cap - s.accepted_bytes) {
            connection.cancel();
            release_echo(s, false);
            Logger::Log("NET234 TCP ABORTED");
            continue;
        }
        if (!s.size && connection.used) {
            s.offset = 0;
            s.size = connection.read(s.pending, sizeof(s.pending));
            s.accepted_bytes += s.size;
            s.progress = tcp_now_ms;
        }
        if (s.size) {
            const auto sent = connection.write(s.pending + s.offset, s.size - s.offset, true);
            s.offset += sent;
            if (sent) s.progress = tcp_now_ms;
            if (s.offset == s.size) s.offset = s.size = 0;
        }
        if (!s.size && connection.state == Client::State::Eof && connection.close()) {
            release_echo(s, false);
            Logger::Log("NET234 TCP CLOSED");
        }
    }
}
#endif

err_t output(netif*, pbuf* p, const ip4_addr_t* dest) {
#ifdef KOS_USER_TCP_LOCAL
    // lwIP's internal loopif carries localhost traffic. This is the physical
    // interface output, so nothing in the application profile may use it.
    (void)p;
    (void)dest;
    return ERR_RTE;
#else
    if (!p || !dest || p->tot_len > mtu || p->tot_len < 40) return ERR_VAL;
    uint8_t packet[mtu];
    if (pbuf_copy_partial(p, packet, p->tot_len, 0) != p->tot_len) return ERR_BUF;
    const auto dst = host_word(*dest);
#ifdef KOS_TCP_SERVER_TEST
    if (dst != server_peer || packet[0] != 0x45 ||
        ((unsigned(packet[20]) << 8) | packet[21]) != server_port) return ERR_RTE;
#endif
#ifdef KOS_TCP_PASSIVE_TEST
#ifdef KOS_USER_TCP_E1000
    if (!private_server_link(link)) return ERR_RTE;
#endif
    if (dst != passive_peer || packet[0] != 0x45 || packet[9] != 6 ||
        ((unsigned(packet[20]) << 8) | packet[21]) != passive_port) return ERR_RTE;
#elif defined(KOS_USER_NET_WEB)
    if (dst != ClientWord(packet + 16)) return ERR_RTE;
#ifdef KOS_USER_TCP_SERVER
    // The web server's connections to subnet peers (#615)
    if (!ProfilePacket(packet, p->tot_len, link.ip, link.mask, link.gateway, true) &&
        !kos::net::tcp_server::ServerPacket(packet, p->tot_len, link.ip, link.mask, server_lan_port, true))
        return ERR_RTE;
#else
    if (!ProfilePacket(packet, p->tot_len, link.ip, link.mask, link.gateway, true)) return ERR_RTE;
#endif
#elif defined(KOS_USER_TCP_CLIENT)
    if (dst != mailbox_ip || !PrivateClientLink(link.ip, link.mask, link.gateway) ||
        !PrivateClientPacket(packet, p->tot_len, link.ip, true)) return ERR_RTE;
#elif defined(KOS_TCP_MAILBOX_TEST)
    if (dst != mailbox_ip || packet[0] != 0x45) return ERR_RTE;
    const unsigned mailbox_dest_port = (unsigned(packet[22]) << 8) | packet[23];
    if (mailbox_dest_port == mailbox_timeout_port) return ERR_OK; // synthetic timeout, no frame
    if (mailbox_dest_port != mailbox_port && mailbox_dest_port != mailbox_port + 1) return ERR_RTE;
#endif
#ifdef KOS_TCP_LWIP_TEST
    const unsigned port = (unsigned(packet[22]) << 8) | packet[23];
    if (dst == fixture_ip && (packet[33] & 0x12u) == 0x02u) {
        if (port == cancel_port) {
            discarded_cancel = true;
            return ERR_OK; // Do not put the cancellation probe on the wire.
        }
        if (!discarded_syn) {
            discarded_syn = true;
            return ERR_OK; // Private fixture models one lost SYN on the wire.
        }
        retransmitted = true;
    }
    // Leave the first stream's incoming reorder/duplicate case independent.
    // On the second stream, drop one actual outbound data segment below lwIP.
    const bool fixture_payload = dst == fixture_ip && port == fixture_port + 1 &&
        packet[0] == 0x45 && packet[9] == 6 && (packet[32] >> 4) >= 5 &&
        p->tot_len > 20u + unsigned(packet[32] >> 4) * 4u;
    uint32_t payload_seq = 0;
    if (fixture_payload) {
        payload_seq = (uint32_t(packet[24]) << 24) | (uint32_t(packet[25]) << 16) |
                      (uint32_t(packet[26]) << 8) | packet[27];
        if (!discarded_payload) {
            discarded_payload = true;
            discarded_payload_seq = payload_seq;
            Logger::Log("NET158 TCP PAYLOAD DROPPED");
            return ERR_OK;
        }
    }
#endif
    const auto hop = (dst & link.mask) == (link.ip & link.mask) ? dst : link.gateway;
    const bool ask = !requested || last_hop != hop || tcp_now_ms - last_arp_ms >= arp_retry_ms;
    switch (Transmit(link, dst, packet, p->tot_len, ask)) {
    case SendResult::Sent:
#ifdef KOS_TCP_LWIP_TEST
        if (fixture_payload && !retransmitted_payload && payload_seq == discarded_payload_seq) {
            retransmitted_payload = true;
            Logger::Log("NET158 TCP PAYLOAD RETRANSMITTED");
        }
        if (dst == fixture_ip && port >= fixture_port && port < fixture_port + 2) {
            const unsigned i = port - fixture_port;
            if (packet[33] & 0x01u) fin[i] = true;
            if ((packet[33] & 0x12u) == 0x10u && packet[34] == 0 && packet[35] == 0)
                advertised_zero[i] = true;
        }
#endif
        return ERR_OK;
    case SendResult::NoRoute: return ERR_RTE;
    case SendResult::Retry:
        if (ask) { requested = true; last_hop = hop; last_arp_ms = tcp_now_ms; }
        return ERR_MEM;
    }
    return ERR_IF;
#endif
}

err_t netif_init_port(netif* n) {
    n->name[0] = 'k';
    n->name[1] = 't';
    n->mtu = mtu;
    n->output = output;
    return ERR_OK;
}

void update_link() {
#ifdef KOS_USER_TCP_LOCAL
    // Localhost must not be reset or enabled by a physical link/address change.
    return;
#endif
    const auto current = ReadLink();
    if (current.generation == link.generation) return;
    // Invalidate queued input from the old interface generation and discard
    // old connections without transmitting RST from a reassigned address.
    {
        QueueGuard guard;
        ingress = false;
        head = tail = queued = 0;
        owner_generation = current.generation;
    }
#ifdef KOS_TCP_SERVER_TEST
    stop_server();
#endif
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
    clear_mailbox_inventory();
#endif
#ifdef KOS_TCP_PASSIVE_TEST
    stop_passive(KOS_SC_E_IO);
#endif
#ifdef KOS_USER_TCP_SERVER
    // A listener on the old address goes; one on 127.0.0.1 stays, and so do
    // the connections of the loop interface, which no address change affects
    if (server_listener.pcb && server_listener.scope != kos::net::tcp_server::Scope::Loopback)
        stop_server_listener(KOS_SC_E_IO);
    server_lan_port = 0;
    auto abandon_remote = [](tcp_pcb* const& list) {
        for (bool again = true; again;) {
            again = false;
            for (auto* pcb = list; pcb; pcb = pcb->next)
                if (!ip4_addr_isloopback(ip_2_ip4(&pcb->local_ip))) {
                    tcp_abandon(pcb, 0);  // unlinks it; walk the list again
                    again = true;
                    break;
                }
        }
    };
    abandon_remote(tcp_active_pcbs);
    abandon_remote(tcp_tw_pcbs);
    abandon_remote(tcp_bound_pcbs);
#else
    while (tcp_active_pcbs) tcp_abandon(tcp_active_pcbs, 0);
    while (tcp_tw_pcbs) tcp_abandon(tcp_tw_pcbs, 0);
    while (tcp_bound_pcbs) tcp_abandon(tcp_bound_pcbs, 0);
#endif
    netif_set_down(&iface);
    link = current;
    requested = false;
    const auto ip = net_word(link.ip), mask = net_word(link.mask), gateway = net_word(link.gateway);
    netif_set_addr(&iface, &ip, &mask, &gateway);
    netif_set_link_up(&iface);
    if (link.ip) netif_set_up(&iface);
    QueueGuard guard;
#if defined(KOS_TCP_LWIP_TEST) || defined(KOS_TCP_MAILBOX_TEST) || defined(KOS_TCP_SERVER_TEST)
#ifdef KOS_USER_TCP_E1000
    ingress = private_server_link(link);
#elif defined(KOS_USER_NET_WEB)
    ingress = WebLink(link.ip, link.mask, link.gateway);
#elif defined(KOS_USER_TCP_CLIENT)
    ingress = PrivateClientLink(link.ip, link.mask, link.gateway);
#else
    ingress = link.ip != 0;
#endif
#else
    // No endpoint is enabled in #232. #158 will enable input while a
    // registered client endpoint exists, once production entropy is ready.
    ingress = false;
#endif
}

bool dequeue(Packet& packet) {
    QueueGuard guard;
    if (!queued) return false;
    const auto& src = queue[head];
    packet.generation = src.generation;
    packet.len = src.len;
    memcpy(packet.bytes, src.bytes, src.len);
    head = (head + 1) % depth;
    --queued;
    return true;
}

void deliver(const Packet& packet) {
    if (packet.generation != link.generation || !link.ip) return;
#ifdef KOS_USER_NET_WEB
    const auto* b = packet.bytes;
#ifdef KOS_USER_TCP_SERVER
    // The web server (#615): a subnet peer's packet to the LAN/all
    // listener's port. A new connection needs that listener open and a
    // seeded ISN ready (kos_lwip_private_isn); the rest of the connection
    // must match a live PCB below, like every other packet.
    const bool server = kos::net::tcp_server::ServerPacket(b, packet.len, link.ip, link.mask,
                                                           server_lan_port, false);
    const bool opening = server && kos::net::tcp_server::OpeningSegment(b, packet.len);
    if (opening && (!server_listener.pcb || server_listener.port != server_lan_port ||
                    server_listener.scope == kos::net::tcp_server::Scope::Loopback ||
                    !passive_isn_count)) return;
    if (!server && !ProfilePacket(b, packet.len, link.ip, link.mask, link.gateway, false)) return;
#else
    constexpr bool opening = false;
    if (!ProfilePacket(b, packet.len, link.ip, link.mask, link.gateway, false)) return;
#endif
    // Do not feed unsolicited packets to lwIP (which would emit a reset).
    // Only the worker owns these lists; TIME_WAIT still needs to finish.
    auto matches = [b](const tcp_pcb* pcb) {
        for (; pcb; pcb = pcb->next) {
            if (host_word(*ip_2_ip4(&pcb->local_ip)) == ClientWord(b + 16) &&
                host_word(*ip_2_ip4(&pcb->remote_ip)) == ClientWord(b + 12) &&
                pcb->local_port == ClientPort(b + 22) &&
                pcb->remote_port == ClientPort(b + 20)) return true;
        }
        return false;
    };
    if (!opening && !matches(tcp_active_pcbs) && !matches(tcp_tw_pcbs)) return;
#elif defined(KOS_USER_TCP_CLIENT)
    if (!PrivateClientLink(link.ip, link.mask, link.gateway) ||
        (!tcp_active_pcbs && !tcp_tw_pcbs) ||
        !PrivateClientPacket(packet.bytes, packet.len, link.ip, false)) return;
#endif
#ifdef KOS_TCP_PASSIVE_TEST
    const auto* b = packet.bytes;
#ifdef KOS_USER_TCP_E1000
    // No SYN is delivered without an authorized live listener. Existing
    // accepted streams and TIME_WAIT may finish after the listener closes.
    if (!private_server_link(link) ||
        (!passive_listener && (!tcp_active_pcbs && !tcp_tw_pcbs)) ||
        (!passive_listener && (b[33] & 0x12u) == 0x02u)) return;
#endif
    if (b[0] != 0x45 || b[9] != 6 ||
        ((uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) |
         (uint32_t(b[14]) << 8) | b[15]) != passive_peer ||
        ((unsigned(b[22]) << 8) | b[23]) != passive_port) return;
#elif defined(KOS_TCP_SERVER_TEST)
    const auto* b = packet.bytes;
    if (b[0] != 0x45 || b[9] != 6 ||
        ((uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) |
         (uint32_t(b[14]) << 8) | b[15]) != server_peer ||
        ((unsigned(b[22]) << 8) | b[23]) != server_port) return;
#endif
    auto* p = pbuf_alloc(PBUF_RAW, packet.len, PBUF_POOL);
    if (!p) return;
    if (pbuf_take(p, packet.bytes, packet.len) != ERR_OK) {
        pbuf_free(p);
        return;
    }
    if (iface.input(p, &iface) != ERR_OK) pbuf_free(p);
}

#ifdef KOS_TCP_LWIP_TEST
bool fixture_data(const Packet& p, uint32_t& seq) {
    const auto* b = p.bytes;
    if (p.len < 41 || b[0] != 0x45 || b[9] != 6 ||
        b[12] != 10 || b[13] != 0 || b[14] != 2 || b[15] != 100 ||
        ((unsigned(b[20]) << 8) | b[21]) != fixture_port ||
        (b[32] >> 4) < 5 || 20u + unsigned(b[32] >> 4) * 4u >= p.len) return false;
    seq = (uint32_t(b[24]) << 24) | (uint32_t(b[25]) << 16) |
          (uint32_t(b[26]) << 8) | b[27];
    return true;
}
#endif

void service_input() {
    Packet packet;
    for (unsigned i = 0; i < batch && dequeue(packet); ++i) {
#ifdef KOS_TCP_LWIP_TEST
        uint32_t seq;
        if (!reordered_data && packet.generation == link.generation && fixture_data(packet, seq)) {
            if (!held_data) {
                delayed = packet;
                held_data = true;
                held_seq = seq;
                held_since = tcp_now_ms;
                continue;
            }
            const auto delta = seq - held_seq;
            if (!delta) continue;
            if (delta < 0x80000000u) {
                deliver(packet);
                deliver(delayed);
                // Inject one repeat of the same valid segment. The exact
                // byte stream must still reach the application only once.
                deliver(delayed);
                Logger::Log("NET158 TCP DUPLICATE DELIVERED");
                held_data = false;
                reordered_data = true;
                continue;
            }
        }
#endif
        deliver(packet);
    }
#ifdef KOS_TCP_LWIP_TEST
    if (held_data && tcp_now_ms - held_since >= 1000u) {
        deliver(delayed);
        held_data = false;
    }
#endif
}

void sample_clock() {
    const auto* timer = services::g_timer_handler_for_services;
    if (!timer || !timer->GetFrequency()) return;
    const uint32_t tick = timer->GetTickCount();
    const uint64_t units = uint64_t(tick - last_tick) * 1000u + fraction;
    last_tick = tick;
    const uint32_t hz = timer->GetFrequency();
    tcp_now_ms += static_cast<uint32_t>(units / hz);
    fraction = static_cast<uint32_t>(units % hz);
}

#if defined(KOS_TCP_MEMORY_TEST) || defined(KOS_RING3_TCP_MEMORY_TEST)
// Sample on the only lwIP worker. The counters record allocator high-water
// marks even between checkpoints; the normal image exposes no stats API.
struct MemoryMetric {
    const char* name;
    const stats_mem* stats;
    uint32_t capacity;
    uint32_t baseline;
};
#ifdef KOS_RING3_TCP_MEMORY_TEST
MemoryMetric metrics[6]{};
constexpr char memory_prefix[] = "NET237 RING3";
uint32_t ring3_memory_request;
#else
MemoryMetric metrics[5]{};
constexpr char memory_prefix[] = "NET158 TCP";
#endif
uint32_t memory_final_since;
bool memory_pending, memory_done;

void init_memory_probe() {
    metrics[0] = {"heap-bytes", &lwip_stats.mem, MEM_SIZE, lwip_stats.mem.used};
    auto pool = [](const char* name, unsigned type, uint32_t capacity) {
        const auto* stats = lwip_stats.memp[type];
        return MemoryMetric{name, stats, capacity, stats->used};
    };
    metrics[1] = pool("tcp-pcb", MEMP_TCP_PCB, MEMP_NUM_TCP_PCB);
    metrics[2] = pool("tcp-seg", MEMP_TCP_SEG, MEMP_NUM_TCP_SEG);
    metrics[3] = pool("pbuf-pool", MEMP_PBUF_POOL, PBUF_POOL_SIZE);
    metrics[4] = pool("pbuf-header", MEMP_PBUF, MEMP_NUM_PBUF);
#ifdef KOS_RING3_TCP_MEMORY_TEST
    metrics[5] = pool("tcp-listen", MEMP_TCP_PCB_LISTEN, MEMP_NUM_TCP_PCB_LISTEN);
#endif
}

bool memory_balanced() {
    for (const auto& metric : metrics)
        if (metric.stats->used != metric.baseline) return false;
    return true;
}

void report_memory_probe() {
    for (const auto& metric : metrics) {
        char line[115]{};
        kos::sys::snprintf(line, sizeof(line),
            "%s MEMORY %s baseline=%u used=%u peak=%u cap=%u",
            memory_prefix, metric.name, metric.baseline, uint32_t(metric.stats->used),
            uint32_t(metric.stats->max), metric.capacity);
        Logger::Log(line);
    }
    char line[115]{};
#ifdef KOS_RING3_TCP_MEMORY_TEST
    kos::sys::snprintf(line, sizeof(line),
        "NET237 RING3 MEMORY fixed mailbox=%u streams=%u queue=%u",
        unsigned(sizeof(mailbox)), unsigned(sizeof(sockets)), unsigned(sizeof(queue)));
#else
    kos::sys::snprintf(line, sizeof(line),
        "NET158 TCP MEMORY fixed client=%u queue=%u",
        unsigned(sizeof(client)), unsigned(sizeof(queue)));
#endif
    Logger::Log(line);
}

#ifdef KOS_TCP_MEMORY_TEST
void service_memory_probe() {
    if (!done || memory_done) return;
    if (!memory_pending) {
        memory_pending = true;
        memory_final_since = tcp_now_ms;
    }
    // A real FIN may leave a PCB in FIN_WAIT/TIME_WAIT. Poll its actual
    // release, without a forced abort or shortening lwIP's timers.
    const bool settled = memory_balanced();
    if (!settled && tcp_now_ms - memory_final_since < 140000u) return;
    report_memory_probe();
    bool within_limits = settled;
    for (const auto& metric : metrics)
        within_limits &= metric.stats->max <= metric.capacity;
    // The test must have measured live resources, not just an idle stack.
    for (unsigned i = 0; i < 4; ++i)
        within_limits &= metrics[i].stats->max > metrics[i].baseline;
    Logger::Log(within_limits ? "NET158 TCP MEMORY PASS" : "NET158 TCP MEMORY FAIL");
    memory_done = true;
}
#else
void service_ring3_memory_probe() {
    if (!__atomic_load_n(&ring3_memory_request, __ATOMIC_ACQUIRE) || memory_done) return;
    if (!memory_pending) {
        memory_pending = true;
        memory_final_since = tcp_now_ms;
    }
    unsigned occupied;
    {
        MailboxGuard guard;
        occupied = mailbox.occupied_slots();
    }
    bool worker_clear = !passive_listener && !passive_waiting.pcb && !passive_accept.handle;
    for (const auto& socket : sockets)
        worker_clear &= !socket.client.pcb && !socket.client.used && !socket.connecting &&
                        !socket.pending_read.handle && !socket.pending_connect.handle;
    const bool settled = memory_balanced() && !occupied && worker_clear;
    // Do not alter TCP timers to obtain a pass; FIN may leave a real TIME_WAIT PCB.
    if (!settled && tcp_now_ms - memory_final_since < 140000u) return;
    report_memory_probe();
    char line[100]{};
    kos::sys::snprintf(line, sizeof(line),
        "NET237 RING3 MEMORY cleanup slots=%u worker_clear=%u",
        occupied, unsigned(worker_clear));
    Logger::Log(line);
    bool within = settled;
    for (const auto& metric : metrics) within &= metric.stats->max <= metric.capacity;
    // Must have measured heap, connected PCB, segment and listening PCB use.
    constexpr unsigned required[] = {0u, 1u, 2u, 5u};
    for (const unsigned i : required)
        within &= metrics[i].stats->max > metrics[i].baseline;
    Logger::Log(within ? "NET237 RING3 MEMORY PASS" : "NET237 RING3 MEMORY FAIL");
    memory_done = true;
}
#endif
#endif

#ifdef KOS_TCP_LWIP_TEST
void fail_probe(const char* reason) {
    Logger::LogKV("NET158 failure", reason);
    client.cancel();
    if (!failed) Logger::Log("NET158 TCP CLIENT FAIL");
    failed = true;
}

uint8_t pattern(unsigned offset, unsigned salt) {
    return static_cast<uint8_t>(offset * 31 + (offset >> 8) + salt + round);
}

void service_probe() {
    if (done || failed || !link.ip) return;
    if (!initialized) {
        initialized = true;
        start_ms = tcp_now_ms;
        Logger::Log("NET158 TCP CLIENT START");
        ip_addr_t peer;
        IP_ADDR4(&peer, 10, 0, 2, 100);
        if (!client.connect(peer, cancel_port)) fail_probe("timeout connect");
        return;
    }
    if (tcp_now_ms - start_ms > 45000u) { fail_probe("overall timeout"); return; }
    if (cleanup_round < cleanup_rounds) {
        client.expire(250);
        if (client.state == Client::State::Connecting) return;
        if (client.state != Client::State::Error || client.pcb || client.used) {
            fail_probe("timeout cleanup"); return;
        }
        ip_addr_t peer;
        IP_ADDR4(&peer, 10, 0, 2, 100);
        if (!client.connect(peer, cancel_port)) { fail_probe("cancel connect"); return; }
        client.cancel();
        if (client.pcb || client.state != Client::State::Idle || client.used) {
            fail_probe("cancel cleanup"); return;
        }
#ifdef KOS_TCP_MEMORY_TEST
        if (!memory_balanced()) {
            report_memory_probe();
            fail_probe("resource baseline after timeout/cancel"); return;
        }
#endif
        if (++cleanup_round < cleanup_rounds) {
            if (!client.connect(peer, cancel_port)) fail_probe("repeat timeout connect");
            return;
        }
        Logger::Log("NET158 TCP CLEANUP REUSED");
    }
    client.expire(20000);
    if (client.state == Client::State::Error) { fail_probe("TCP client error or connect timeout"); return; }
    if (client.state == Client::State::Idle) {
        ip_addr_t peer;
        IP_ADDR4(&peer, 10, 0, 2, 100);
        if (!client.connect(peer, fixture_port + round)) fail_probe("fixture connect");
        return;
    }
    uint8_t bytes[719];
    if (sent < payload_size && client.state == Client::State::Connected) {
        const auto left = payload_size - sent;
        const auto n = left < sizeof(bytes) ? left : sizeof(bytes);
        for (unsigned i = 0; i < n; ++i) bytes[i] = pattern(sent + i, 19);
        sent += client.write(bytes, n);
    }
    // Block the consumer until a zero window is actually sent, then keep
    // it stalled briefly. No receive credits may be returned before read.
    if (!window_released) {
        if (client.state != Client::State::Connected) return;
        if (!window_full) {
            if (!advertised_zero[round]) return;
            window_full = true;
            window_full_since = tcp_now_ms;
        }
        if (client.used != TCP_WND || client.pcb->rcv_wnd != 0) {
            fail_probe("closed receive window changed without a read"); return;
        }
        if (tcp_now_ms - window_full_since < window_hold_ms) return;
        window_released = true;
        Logger::Log("NET158 TCP ZERO WINDOW OBSERVED");
    }
    // Read less than one segment at a time so reopening also exercises
    // partial reads and window updates.
    const auto n = client.read(bytes, 331);
    for (unsigned i = 0; i < n; ++i) {
        if (received >= payload_size || bytes[i] != pattern(received, 83)) {
            fail_probe("payload mismatch");
            return;
        }
        ++received;
    }
    if (client.state == Client::State::Eof && !client.used && received != payload_size) {
        fail_probe("early EOF");
        return;
    }
    if (sent != payload_size || received != payload_size || client.used) return;
    if (!client.close()) return;
    if (!fin[round]) { fail_probe("FIN was not transmitted"); return; }
    Logger::Log("NET158 TCP STREAM CLOSED");
    if (++round < 2) {
        sent = received = 0;
        window_full = window_released = false;
    } else if (discarded_syn && retransmitted && discarded_cancel && reordered_data &&
               discarded_payload && retransmitted_payload) {
        done = true;
        Logger::Log("NET158 TCP CLIENT PASS (stream, reorder, FIN, timeout, cancel, reconnect)");
    } else {
        fail_probe("missing cancellation, reorder or loss recovery marker");
    }
}
#endif

void worker() {
    sample_clock();
    lwip_init();
    if (!netif_add_noaddr(&iface, nullptr, netif_init_port, ip4_input)) {
        Logger::Log("lwIP: could not initialize IPv4 port");
        return;
    }
    netif_set_default(&iface);
#if defined(KOS_TCP_MEMORY_TEST) || defined(KOS_RING3_TCP_MEMORY_TEST)
    init_memory_probe();
#endif
    for (;;) {
        sample_clock();
        update_link();
        service_input();
#ifdef KOS_RING3_LOOPBACK_TEST
        netif_poll_all();
#elif defined(KOS_USER_TCP_SERVER)
        if (server_listener.pcb) {
            (void)refill_passive_isn();
            if (passive_isn_count == passive_isn_capacity) netif_poll_all();
        } else {
            if (passive_isn_count) clear_passive_isn();
            netif_poll_all();
        }
#endif
        sys_check_timeouts();
#ifdef KOS_TCP_SERVER_TEST
        service_server();
#ifdef KOS_TCP_SS_TEST
        publish_server_inventory();
#endif
#endif
#ifdef KOS_TCP_MAILBOX_TEST
        service_mailboxes();
#if defined(KOS_RING3_LOOPBACK_TEST) && !defined(KOS_RING3_LOOPBACK_PAIR_TEST)
        service_loopback_peer();
#endif
#if defined(KOS_TCP_SS_TEST) && defined(KOS_RING3_TCP_TEST)
        publish_mailbox_inventory();
#endif
#if defined(KOS_TCP_PASSIVE_TEST) && !defined(KOS_RING3_PASSIVE_TEST)
        service_passive_fixture();
#elif !defined(KOS_RING3_TCP_TEST)
        service_mailbox_fixture();
#endif
#endif
#ifdef KOS_TCP_LWIP_TEST
        service_probe();
#ifdef KOS_TCP_MEMORY_TEST
        service_memory_probe();
#endif
#endif
#ifdef KOS_RING3_TCP_MEMORY_TEST
        service_ring3_memory_probe();
#endif
        kos::process::SchedulerAPI::SleepThread(worker_ms);
    }
}
}

#ifdef KOS_RING3_TCP_MEMORY_TEST
void RequestRing3MemoryReport() {
    __atomic_store_n(&ring3_memory_request, 1u, __ATOMIC_RELEASE);
}
#endif

#ifdef KOS_TCP_MAILBOX_TEST
#ifdef KOS_RING3_LOOPBACK_PAIR_TEST
int32_t OpenMailboxLoopback(uint32_t owner, uint32_t address, uint32_t port,
                            uint32_t timeout_ms, uint32_t uid) {
    if (!port || port > 65535u || timeout_ms < 100u || timeout_ms > 5000u)
        return KOS_SC_E_ARGUMENT;
    // The address and port are inputs, not authority to change the peer.
    if (address != passive_peer || port != passive_port) return KOS_SC_E_ACCESS;
    Mailbox::Command cmd{};
    cmd.op = MailOp::Connect;
    cmd.ipv4 = address;
    cmd.port = uint16_t(port);
    cmd.timeout_ms = uint16_t(timeout_ms);
    MailboxGuard guard;
    const auto handle = mailbox.open(owner, cmd, uid);
    return handle ? int32_t(handle) : KOS_SC_E_CAPACITY;
}
#elif defined(KOS_USER_TCP_CLIENT)
int32_t OpenMailboxPrivateClient(uint32_t owner, uint32_t address, uint32_t port,
                                uint32_t timeout_ms, uint32_t uid) {
    if (!port || port > 65535u || timeout_ms < 100u || timeout_ms > 5000u)
        return KOS_SC_E_ARGUMENT;
#ifdef KOS_USER_NET_WEB
    const auto candidate = ReadLink();
    if (!WebLink(candidate.ip, candidate.mask, candidate.gateway))
        return KOS_SC_E_UNAVAILABLE;
    if (!ProfileEndpoint(address, port, candidate.ip, candidate.mask, candidate.gateway))
        return KOS_SC_E_ACCESS;
#else
    if (!PrivateClientEndpoint(address, port)) return KOS_SC_E_ACCESS;
    const auto candidate = ReadLink();
    if (!PrivateClientLink(candidate.ip, candidate.mask, candidate.gateway))
        return KOS_SC_E_UNAVAILABLE;
#endif
    Mailbox::Command cmd{};
    cmd.op = MailOp::Connect;
    cmd.ipv4 = address;
    cmd.port = uint16_t(port);
    cmd.timeout_ms = uint16_t(timeout_ms);
    MailboxGuard guard;
    const auto handle = mailbox.open(owner, cmd, uid);
    return handle ? int32_t(handle) : KOS_SC_E_CAPACITY;
}
#ifdef KOS_USER_PORTCHECK
// The ipinfo applet's RDAP connection (#444): the caller already checked
// that `address` is one of the servers its launcher chose
int32_t OpenMailboxIpinfo(uint32_t owner, uint32_t address, uint32_t timeout_ms, uint32_t uid) {
    if (timeout_ms < 100u || timeout_ms > 5000u) return KOS_SC_E_ARGUMENT;
    const auto candidate = ReadLink();
    if (!WebLink(candidate.ip, candidate.mask, candidate.gateway)) return KOS_SC_E_UNAVAILABLE;
    if (!RdapEndpoint(address, 443, candidate.ip, candidate.mask, candidate.gateway)) return KOS_SC_E_ACCESS;
    Mailbox::Command cmd{};
    cmd.op = MailOp::Connect;
    cmd.ipv4 = address;
    cmd.port = 443;
    cmd.timeout_ms = uint16_t(timeout_ms);
    cmd.ipinfo_rdap = true;
    MailboxGuard guard;
    const auto handle = mailbox.open(owner, cmd, uid);
    return handle ? int32_t(handle) : KOS_SC_E_CAPACITY;
}

int32_t OpenMailboxBrowser(uint32_t owner, uint32_t address, uint32_t port, uint32_t timeout_ms, uint32_t uid) {
    if (timeout_ms < 100u || timeout_ms > 5000u) return KOS_SC_E_ARGUMENT;
    const auto candidate = ReadLink();
    if (!WebLink(candidate.ip, candidate.mask, candidate.gateway)) return KOS_SC_E_UNAVAILABLE;
    if (!BrowserEndpoint(address, port, candidate.ip, candidate.mask, candidate.gateway)) return KOS_SC_E_ACCESS;
    Mailbox::Command cmd{};
    cmd.op = MailOp::Connect;
    cmd.ipv4 = address;
    cmd.port = uint16_t(port);
    cmd.timeout_ms = uint16_t(timeout_ms);
    cmd.browser = true;
    MailboxGuard guard;
    const auto handle = mailbox.open(owner, cmd, uid);
    return handle ? int32_t(handle) : KOS_SC_E_CAPACITY;
}

namespace {
// Kernel-owned mailbox owners: user owners carry kIsolatedPidBit instead
constexpr uint32_t kWhoisOwnerBit = 0x40000000u;

// Waits for the reply to the owner's current command and acknowledges it.
// False when none came before `deadline` (tcp_now_ms).
bool whois_wait(uint32_t owner, uint32_t handle, Mailbox::Reply& reply, uint32_t deadline) {
    for (;;) {
        uint32_t ticket = 0;
        bool ready;
        {
            MailboxGuard guard;
            ready = mailbox.peek(owner, handle, reply, ticket);
        }
        if (ready) {
            MailboxGuard guard;
            return mailbox.acknowledge(owner, handle, ticket);
        }
        if (int32_t(tcp_now_ms - deadline) >= 0) return false;
        kos::process::SchedulerAPI::SleepThread(10);
    }
}

bool whois_submit(uint32_t owner, uint32_t handle, const Mailbox::Command& command) {
    MailboxGuard guard;
    return mailbox.submit(owner, handle, command);
}
}  // namespace

int32_t WhoisExchange(uint32_t caller, uint32_t server, const char* query, uint8_t* out,
                      uint32_t cap, uint32_t timeout_ms) {
    if (!query || !out || !cap || timeout_ms < 100u) return KOS_SC_E_ARGUMENT;
    uint32_t length = 0;
    while (query[length])
        if (++length > Mailbox::MaxBytes) return KOS_SC_E_ARGUMENT;
    if (!length) return KOS_SC_E_ARGUMENT;
    const auto now = ReadLink();
    if (!now.ip || !WebLink(now.ip, now.mask, now.gateway)) return KOS_SC_E_UNAVAILABLE;
    if (!WhoisEndpoint(server, 43, now.ip, now.mask, now.gateway)) return KOS_SC_E_ACCESS;

    const uint32_t owner = kWhoisOwnerBit | (caller & 0x3fffffffu) | (caller ? 0u : 1u);
    {
        MailboxGuard guard;
        if (mailbox.holds(owner)) return KOS_SC_E_CAPACITY;   // an exchange is still closing
    }
    const uint32_t deadline = tcp_now_ms + timeout_ms;
    Mailbox::Command cmd{};
    cmd.op = MailOp::Connect;
    cmd.ipv4 = server;
    cmd.port = 43;
    cmd.timeout_ms = uint16_t(timeout_ms < 5000u ? timeout_ms : 5000u);
    cmd.kernel_whois = true;
    uint32_t handle;
    {
        MailboxGuard guard;
        handle = mailbox.open(owner, cmd, 0xffffffffu);   // hidden from ss: no user owns it
    }
    if (!handle) return KOS_SC_E_CAPACITY;
    // The worker frees the PCB; wait for it, so that the caller's next
    // exchange (the next server) can open its own
    auto finish = [&](int32_t result) {
        {
            MailboxGuard guard;
            mailbox.owner_exited(owner);
        }
        for (uint32_t waited = 0; waited < 2000; waited += 10) {
            {
                MailboxGuard guard;
                if (!mailbox.holds(owner)) break;
            }
            kos::process::SchedulerAPI::SleepThread(10);
        }
        return result;
    };

    Mailbox::Reply reply{};
    if (!whois_wait(owner, handle, reply, deadline + 500u)) return finish(KOS_SC_E_TIMEOUT);
    if (reply.result < 0) return finish(reply.result);

    // The question: the whole line, maybe in several writes
    uint32_t sent = 0;
    while (sent < length) {
        Mailbox::Command write{};
        write.op = MailOp::Write;
        write.count = uint16_t(length - sent);
        memcpy(write.bytes, query + sent, write.count);
        if (!whois_submit(owner, handle, write) || !whois_wait(owner, handle, reply, deadline))
            return finish(KOS_SC_E_TIMEOUT);
        if (reply.result > 0) sent += uint32_t(reply.result);
        else if (reply.result == KOS_SC_E_AGAIN) kos::process::SchedulerAPI::SleepThread(10);
        else return finish(reply.result ? reply.result : KOS_SC_E_IO);
    }

    // The answer: until the server closes, the buffer is full or time is up
    uint32_t got = 0;
    int32_t failure = 0;
    while (got < cap) {
        const uint32_t left = deadline - tcp_now_ms;
        if (int32_t(left) <= 100) break;
        Mailbox::Command read{};
        read.op = MailOp::Read;
        read.count = uint16_t(cap - got < Mailbox::MaxBytes ? cap - got : Mailbox::MaxBytes);
        read.timeout_ms = uint16_t(left < Mailbox::MaxReadTimeoutMs ? left : Mailbox::MaxReadTimeoutMs);
        if (!whois_submit(owner, handle, read) || !whois_wait(owner, handle, reply, deadline + 500u)) break;
        if (reply.result == 0) break;                       // the server closed: the whole answer
        if (reply.result == KOS_SC_E_TIMEOUT) continue;     // nothing yet: the deadline decides
        if (reply.result < 0) { failure = reply.result; break; }
        memcpy(out + got, reply.bytes, reply.count);
        got += reply.count;
    }
    if (!got) return finish(failure ? failure : KOS_SC_E_TIMEOUT);
    return finish(int32_t(got));
}
#endif
#else
uint32_t OpenMailboxPeer(uint32_t owner, unsigned peer, uint16_t timeout_ms, uint32_t uid) {
    if (peer > 2) return 0;
    Mailbox::Command cmd{};
    cmd.op = MailOp::Connect;
    cmd.ipv4 = mailbox_ip;
    cmd.port = mailbox_port + peer;
    cmd.timeout_ms = timeout_ms;
    MailboxGuard guard;
    return mailbox.open(owner, cmd, uid);
}
#endif
#ifdef KOS_RING3_PASSIVE_TEST
int32_t OpenMailboxListener(uint32_t owner, uint32_t uid, uint32_t port) {
    if (!port || port > 65535u) return KOS_SC_E_ARGUMENT;
    if (port != passive_port) return KOS_SC_E_ACCESS;
    Mailbox::Command cmd{};
    cmd.op = MailOp::Listen;
    cmd.ipv4 = passive_bind_ip();
    if (!cmd.ipv4) return KOS_SC_E_UNAVAILABLE;
    cmd.port = uint16_t(port);
    MailboxGuard guard;
    const auto request = mailbox.open_listener(owner, cmd, uid);
    switch (request.status) {
    case Mailbox::ListenerOpen::Open: return int32_t(request.handle);
    case Mailbox::ListenerOpen::Busy: return KOS_SC_E_EXISTS;
    case Mailbox::ListenerOpen::Draining: return KOS_SC_E_AGAIN;
    case Mailbox::ListenerOpen::Capacity: return KOS_SC_E_CAPACITY;
    case Mailbox::ListenerOpen::Invalid: return KOS_SC_E_ARGUMENT;
    }
    return KOS_SC_E_OPERATION;
}
#endif
#ifdef KOS_USER_TCP_SERVER
int32_t OpenServerListener(uint32_t owner, uint32_t uid, uint32_t address, uint32_t port) {
    server_policy::Scope scope{};
    const auto allowed = server_policy::AuthorizeListen(address, port, uid, ReadLink().ip, scope);
    if (allowed != KOS_SC_OK) return allowed;
    UserTcpCommand cmd{};
    cmd.op = MailOp::Listen;
    cmd.ipv4 = address;
    cmd.any_address = address == server_policy::AnyAddress;
    cmd.port = uint16_t(port);
    MailboxGuard guard;
    const auto request = server_mailbox.open_listener(owner, cmd, uid);
    switch (request.status) {
    case ServerMailbox::ListenerOpen::Open: return int32_t(request.handle);
    case ServerMailbox::ListenerOpen::Busy: return KOS_SC_E_EXISTS;
    case ServerMailbox::ListenerOpen::Draining: return KOS_SC_E_AGAIN;
    case ServerMailbox::ListenerOpen::Capacity: return KOS_SC_E_CAPACITY;
    case ServerMailbox::ListenerOpen::Invalid: return KOS_SC_E_ARGUMENT;
    }
    return KOS_SC_E_OPERATION;
}
int32_t OpenServerConnect(uint32_t owner, uint32_t address, uint32_t port, uint32_t timeout_ms,
                          uint32_t uid) {
    if (!port || port > 65535u || timeout_ms < 100u || timeout_ms > 5000u) return KOS_SC_E_ARGUMENT;
    // The worker checks the live listener again (ConnectAllowed)
    if (address != server_policy::LoopbackAddress) return KOS_SC_E_ACCESS;
    UserTcpCommand cmd{};
    cmd.op = MailOp::Connect;
    cmd.ipv4 = address;
    cmd.port = uint16_t(port);
    cmd.timeout_ms = uint16_t(timeout_ms);
    MailboxGuard guard;
    const auto handle = server_mailbox.open(owner, cmd, uid);
    return handle ? int32_t(handle) : KOS_SC_E_CAPACITY;
}
bool SubmitServer(uint32_t owner, uint32_t handle, const UserTcpCommand& cmd) {
    MailboxGuard guard;
    return server_mailbox.submit(owner, handle, cmd);
}
int32_t PollServer(uint32_t owner, uint32_t handle, UserTcpReply& reply, uint32_t& ticket) {
    MailboxGuard guard;
    if (!server_mailbox.owns(owner, handle)) return KOS_SC_E_HANDLE;
    return server_mailbox.peek(owner, handle, reply, ticket) ? KOS_SC_OK : KOS_SC_E_AGAIN;
}
bool AcknowledgeServer(uint32_t owner, uint32_t handle, uint32_t ticket) {
    MailboxGuard guard;
    return server_mailbox.acknowledge(owner, handle, ticket);
}
bool CancelServer(uint32_t owner, uint32_t handle) {
    MailboxGuard guard;
    return server_mailbox.cancel(owner, handle);
}
#endif
bool SubmitMailbox(uint32_t owner, uint32_t handle, const Mailbox::Command& cmd) {
    MailboxGuard guard;
    return mailbox.submit(owner, handle, cmd);
}
bool PeekMailbox(uint32_t owner, uint32_t handle, Mailbox::Reply& reply, uint32_t& ticket) {
    MailboxGuard guard;
    return mailbox.peek(owner, handle, reply, ticket);
}
#ifdef KOS_RING3_TCP_TEST
int32_t PollUserMailbox(uint32_t owner, uint32_t handle, Mailbox::Reply& reply, uint32_t& ticket) {
    MailboxGuard guard;
    if (!mailbox.owns(owner, handle)) return KOS_SC_E_HANDLE;
    return mailbox.peek(owner, handle, reply, ticket) ? KOS_SC_OK : KOS_SC_E_AGAIN;
}
#endif
bool AcknowledgeMailbox(uint32_t owner, uint32_t handle, uint32_t ticket) {
    MailboxGuard guard;
    return mailbox.acknowledge(owner, handle, ticket);
}
bool CancelMailbox(uint32_t owner, uint32_t handle) {
    MailboxGuard guard;
    return mailbox.cancel(owner, handle);
}
void ReleaseMailboxOwner(uint32_t owner) {
    MailboxGuard guard;
    mailbox.owner_exited(owner);
#ifdef KOS_USER_TCP_SERVER
    server_mailbox.owner_exited(owner);
#endif
}
#endif

#ifdef KOS_TCP_SS_TEST
kos_user_tcp_inventory_t ReadInventory(uint32_t uid) {
#ifdef KOS_TCP_SERVER_TEST
    InventoryGuard guard;
    return inventory.visible(uid);
#else
    TcpInventory view;
    MailboxGuard guard;
    for (unsigned i = 0; i < Mailbox::Slots; ++i) {
        uint32_t owner_uid{};
        const auto& row = mailbox_snapshot[i];
        if (mailbox.diagnostic_owner(i, row.handle, owner_uid))
            (void)view.add(owner_uid, row.row);
    }
    return view.visible(uid);
#endif
}
#endif

void Enqueue(uint32_t generation, const uint8_t* ip, uint16_t len) {
#ifdef KOS_USER_TCP_LOCAL
    (void)generation; (void)ip; (void)len;
    return; // independent of whatever arrives at the physical NIC
#endif
    if (!ip || len < 40 || len > mtu) return;
    QueueGuard guard;
    if (!ingress || generation != owner_generation) return;
    if (queued == depth) { ++dropped; return; }
    auto& p = queue[tail];
    p.generation = generation;
    p.len = len;
    memcpy(p.bytes, ip, len);
    tail = (tail + 1) % depth;
    ++queued;
}
void StartWorker() {
    static bool launched;
    if (launched || !kos::process::g_thread_manager) return;
    launched = kos::process::ThreadManagerAPI::CreateSystemThread(
        reinterpret_cast<void*>(worker), kos::process::THREAD_SYSTEM_SERVICE,
        16384, kos::process::PRIORITY_LOW, "tcp-ipv4") != 0;
}
}
#endif
