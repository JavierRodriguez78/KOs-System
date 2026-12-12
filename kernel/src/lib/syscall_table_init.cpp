// Syscall table initialization for kernel
// This sets up function pointers at a fixed address so apps can call kernel functions.
// The layout must match KernelSyscallTable in syscall_app_stubs.cpp: only append.

#include <lib/syscalls.hpp>
#include <net/netstack.hpp>
#include <ui/route_map.hpp>
#include <console/logger.hpp>
#include <drivers/net/e1000/e1000_poll.h>

#define SYSCALL_TABLE_ADDR 0x00100000

struct KernelSyscallTable {
    int (*get_net_config)(kos::sys::NetConfig* config);
    int (*get_mac_address)(kos::common::uint8_t mac[6]);
    int (*send_ethernet_frame)(const kos::common::uint8_t* frame, kos::common::uint32_t len);
    void (*rx_poll)(void);
    int (*dns_resolve)(const char* hostname, char* ip_out, int ip_out_size);
    int32_t (*net_ping)(uint32_t dst_ip, uint16_t ident, uint16_t seq, uint8_t ttl,
                        uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out);
    int32_t (*net_resolve)(const char* name, uint32_t* ip_out);
    uint32_t (*uptime_us)(void);
    uint32_t (*uptime_ms)(void);
    int32_t (*net_geo)(uint32_t ip, kos_geo_t* out);
    int32_t (*routemap_open)(const char* host, uint32_t dst_ip);
    int32_t (*routemap_hop)(uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status, const kos_geo_t* geo);
    int32_t (*routemap_done)(int32_t reached);
    int32_t (*net_probe_udp)(uint32_t dst_ip, uint16_t sport, uint16_t dport, uint8_t ttl,
                             uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out);
};

extern "C" {
    int kos_sys_syscall_get_net_config(kos::sys::NetConfig* config);
    int kos_sys_syscall_get_mac_address(kos::common::uint8_t mac[6]);
    int kos_sys_syscall_send_ethernet_frame(const kos::common::uint8_t* frame, kos::common::uint32_t len);
}

namespace {

using namespace kos::net;

// Legacy string-returning resolver kept for old binaries.
int kernel_dns_resolve(const char* hostname, char* ip_str_out, int ip_str_size) {
    if (!hostname || !ip_str_out || ip_str_size < 16) return -1;
    uint32_t ip = 0;
    if (!stack::Resolve(hostname, &ip, 3000)) return -1;
    stack::FormatIp(ip, ip_str_out);
    return 0;
}

int32_t kernel_net_resolve(const char* name, uint32_t* ip_out) {
    return stack::Resolve(name, ip_out, 3000) ? 0 : -1;
}

uint32_t kernel_uptime_us() { return (uint32_t)stack::NowUs(); }
uint32_t kernel_uptime_ms() { return (uint32_t)(stack::NowUs() / 1000u); }

int32_t kernel_routemap_open(const char* host, uint32_t dst_ip) {
    return kos::ui::routemap::Open(host, dst_ip) ? 0 : -1;
}
int32_t kernel_routemap_hop(uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status, const kos_geo_t* geo) {
    kos::ui::routemap::AddHop(ttl, ip, rtt_us, status, geo);
    return 0;
}
int32_t kernel_routemap_done(int32_t reached) {
    kos::ui::routemap::Done(reached != 0);
    return 0;
}

} // namespace

namespace kos {
namespace sys {

void InitializeSyscallTable() {
    KernelSyscallTable* table = (KernelSyscallTable*)SYSCALL_TABLE_ADDR;
    table->get_net_config = kos_sys_syscall_get_net_config;
    table->get_mac_address = kos_sys_syscall_get_mac_address;
    table->send_ethernet_frame = kos_sys_syscall_send_ethernet_frame;
    table->rx_poll = e1000_rx_poll;
    table->dns_resolve = kernel_dns_resolve;
    table->net_ping = net::stack::Ping;
    table->net_resolve = kernel_net_resolve;
    table->uptime_us = kernel_uptime_us;
    table->uptime_ms = kernel_uptime_ms;
    table->net_geo = net::stack::GeoLookup;
    table->routemap_open = kernel_routemap_open;
    table->routemap_hop = kernel_routemap_hop;
    table->routemap_done = kernel_routemap_done;
    table->net_probe_udp = net::stack::ProbeUdp;

    console::Logger::Log("Syscall table initialized at 0x00100000");
}

} // namespace sys
} // namespace kos
