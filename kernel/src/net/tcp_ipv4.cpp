#include <net/tcp_ipv4.hpp>

#ifdef KOS_TCP_LWIP
#include <arch/x86/hardware/cpu/smp.hpp>
#include <console/logger.hpp>
#include <lib/libc/string.h>
#include <process/thread_manager.hpp>
#include <process/scheduler.hpp>
#include <process/timer.hpp>
extern "C" {
#include <lwip/init.h>
#include <lwip/ip4.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/tcp.h>
#include <lwip/timeouts.h>
}

namespace kos::services {
extern kos::process::SchedulerTimerHandler* g_timer_handler_for_services;
}

namespace {
uint32_t tcp_now_ms;
}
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

#ifdef KOS_TCP_LWIP_TEST
constexpr char tx_payload[] = "KOs TCP request";
constexpr char rx_payload[] = "TCP fixture reply";
tcp_pcb* probe;
bool started, done, failed, discarded_syn, retransmitted;
size_t received;
uint32_t start_ms;
#endif

uint32_t host_word(const ip4_addr_t& ip) { return lwip_ntohl(ip4_addr_get_u32(&ip)); }
ip4_addr_t net_word(uint32_t ip) {
    ip4_addr_t address;
    ip4_addr_set_u32(&address, lwip_htonl(ip));
    return address;
}

err_t output(netif*, pbuf* p, const ip4_addr_t* dest) {
    if (!p || !dest || p->tot_len > mtu || p->tot_len < 40) return ERR_VAL;
    uint8_t packet[mtu];
    if (pbuf_copy_partial(p, packet, p->tot_len, 0) != p->tot_len) return ERR_BUF;
    const auto dst = host_word(*dest);
#ifdef KOS_TCP_LWIP_TEST
    if (dst == 0x0a000264u && (packet[33] & 0x12u) == 0x02u) {
        if (!discarded_syn) {
            discarded_syn = true;
            return ERR_OK; // Private fixture models one lost SYN on the wire.
        }
        retransmitted = true;
    }
#endif
    const auto hop = (dst & link.mask) == (link.ip & link.mask) ? dst : link.gateway;
    const bool ask = !requested || last_hop != hop || tcp_now_ms - last_arp_ms >= arp_retry_ms;
    switch (Transmit(link, dst, packet, p->tot_len, ask)) {
    case SendResult::Sent: return ERR_OK;
    case SendResult::NoRoute: return ERR_RTE;
    case SendResult::Retry:
        if (ask) { requested = true; last_hop = hop; last_arp_ms = tcp_now_ms; }
        return ERR_MEM;
    }
    return ERR_IF;
}

err_t netif_init_port(netif* n) {
    n->name[0] = 'k';
    n->name[1] = 't';
    n->mtu = mtu;
    n->output = output;
    return ERR_OK;
}

void update_link() {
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
    while (tcp_active_pcbs) tcp_abandon(tcp_active_pcbs, 0);
    while (tcp_tw_pcbs) tcp_abandon(tcp_tw_pcbs, 0);
    while (tcp_bound_pcbs) tcp_abandon(tcp_bound_pcbs, 0);
    netif_set_down(&iface);
    link = current;
    requested = false;
    const auto ip = net_word(link.ip), mask = net_word(link.mask), gateway = net_word(link.gateway);
    netif_set_addr(&iface, &ip, &mask, &gateway);
    netif_set_link_up(&iface);
    if (link.ip) netif_set_up(&iface);
    QueueGuard guard;
#ifdef KOS_TCP_LWIP_TEST
    ingress = link.ip != 0;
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

void service_input() {
    Packet packet;
    for (unsigned i = 0; i < batch && dequeue(packet); ++i) {
        if (packet.generation != link.generation || !link.ip) continue;
        auto* p = pbuf_alloc(PBUF_RAW, packet.len, PBUF_POOL);
        if (!p) continue; // TCP peers retransmit; pools are deliberately bounded.
        if (pbuf_take(p, packet.bytes, packet.len) != ERR_OK) {
            pbuf_free(p);
            continue;
        }
        if (iface.input(p, &iface) != ERR_OK) pbuf_free(p);
    }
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

#ifdef KOS_TCP_LWIP_TEST
void fail_probe() {
    if (!failed && !done) Logger::Log("NET232 TCP PROBE FAIL");
    failed = true;
}
void tcp_error(void*, err_t) {
    probe = nullptr;
    fail_probe();
}
err_t tcp_receive(void*, tcp_pcb* pcb, pbuf* p, err_t err) {
    if (!p) {
        if (received != sizeof(rx_payload) - 1) fail_probe();
        return ERR_OK;
    }
    char bytes[sizeof(rx_payload) - 1];
    const unsigned len = p->tot_len;
    if (err != ERR_OK || len > sizeof(bytes) - received ||
        pbuf_copy_partial(p, bytes, len, 0) != len ||
        memcmp(bytes, rx_payload + received, len) != 0) {
        pbuf_free(p);
        fail_probe();
        return ERR_OK;
    }
    received += len;
    tcp_recved(pcb, len);
    pbuf_free(p);
    return ERR_OK;
}
err_t tcp_connected(void*, tcp_pcb* pcb, err_t err) {
    if (err != ERR_OK || tcp_write(pcb, tx_payload, sizeof(tx_payload) - 1,
                                    TCP_WRITE_FLAG_COPY) != ERR_OK) {
        fail_probe();
        return ERR_OK;
    }
    (void)tcp_output(pcb);
    return ERR_OK;
}

void service_probe() {
    if (done || failed) return;
    if (!started && link.ip) {
        // Only the explicit fixture build initiates a connection. QEMU routes
        // this fixed private guestfwd target to a loopback-only host listener.
        started = true;
        start_ms = tcp_now_ms;
        Logger::Log("NET232 TCP PROBE START");
        probe = tcp_new_ip_type(IPADDR_TYPE_V4);
        if (!probe) { fail_probe(); return; }
        tcp_err(probe, tcp_error);
        tcp_recv(probe, tcp_receive);
        ip_addr_t peer;
        IP_ADDR4(&peer, 10, 0, 2, 100);
        if (tcp_connect(probe, &peer, 19000, tcp_connected) != ERR_OK) {
            tcp_err(probe, nullptr);
            tcp_abort(probe);
            probe = nullptr;
            fail_probe();
        }
    }
    if (probe && received == sizeof(rx_payload) - 1 && retransmitted) {
        tcp_err(probe, nullptr);
        if (tcp_close(probe) == ERR_OK) {
            probe = nullptr;
            done = true;
            Logger::Log("NET232 TCP PROBE PASS (data, SYN retransmission)");
        }
    }
    if (started && !done && tcp_now_ms - start_ms > 30000u) {
        if (probe) {
            tcp_err(probe, nullptr);
            tcp_abort(probe);
            probe = nullptr;
        }
        fail_probe();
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
    for (;;) {
        sample_clock();
        update_link();
        service_input();
        sys_check_timeouts();
#ifdef KOS_TCP_LWIP_TEST
        service_probe();
#endif
        kos::process::SchedulerAPI::SleepThread(worker_ms);
    }
}
}

void Enqueue(uint32_t generation, const uint8_t* ip, uint16_t len) {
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
