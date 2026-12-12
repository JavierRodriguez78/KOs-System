// Syscall table: fixed memory location where kernel stores function pointers
// Apps can call kernel functions through this table

#include <lib/syscalls.hpp>
#include <lib/libc/net.h>

// Fixed address for syscall table - must match kernel's definition
#define SYSCALL_TABLE_ADDR 0x00100000

// Layout must match syscall_table_init.cpp: only append.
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
};

// Access the kernel's syscall table
static KernelSyscallTable* get_syscall_table() {
    return (KernelSyscallTable*)SYSCALL_TABLE_ADDR;
}

extern "C" {

int kos_sys_syscall_get_net_config(kos::sys::NetConfig* config) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->get_net_config) {
        return table->get_net_config(config);
    }
    return -1;
}

int kos_sys_syscall_get_mac_address(kos::common::uint8_t mac[6]) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->get_mac_address) {
        return table->get_mac_address(mac);
    }
    return -1;
}

int kos_sys_syscall_send_ethernet_frame(const kos::common::uint8_t* frame, kos::common::uint32_t len) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->send_ethernet_frame) {
        return table->send_ethernet_frame(frame, len);
    }
    return -1;
}

void kos_sys_syscall_rx_poll(void) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->rx_poll) {
        table->rx_poll();
    }
}

// DNS resolve syscall - runs entirely in kernel
int kos_dns_resolve(const char* hostname, char* ip_str_out, int ip_str_size) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->dns_resolve) {
        return table->dns_resolve(hostname, ip_str_out, ip_str_size);
    }
    return -1;
}

int32_t kos_net_ping(uint32_t dst_ip, uint16_t ident, uint16_t seq, uint8_t ttl,
                     uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->net_ping) {
        return table->net_ping(dst_ip, ident, seq, ttl, payload_len, timeout_ms, out);
    }
    if (out) out->status = KOS_PING_ERROR;
    return KOS_PING_ERROR;
}

int32_t kos_net_resolve(const char* name, uint32_t* ip_out) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->net_resolve) return table->net_resolve(name, ip_out);
    return -1;
}

uint32_t kos_uptime_us(void) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->uptime_us) return table->uptime_us();
    return 0;
}

uint32_t kos_uptime_ms(void) {
    KernelSyscallTable* table = get_syscall_table();
    if (table && table->uptime_ms) return table->uptime_ms();
    return 0;
}

} // extern "C"
