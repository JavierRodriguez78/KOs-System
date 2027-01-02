#pragma once

// Kernel-thread-only raw API. KOs retains Ethernet, ARP, DHCP, UDP and DNS.
#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0
#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_TCP 1
#define LWIP_ALTCP 0
#define LWIP_UDP 0
#define LWIP_RAW 0
#define LWIP_ICMP 0
#define LWIP_DHCP 0
#define LWIP_DNS 0
#define LWIP_AUTOIP 0
#define LWIP_IGMP 0
#define LWIP_ARP 0
#define LWIP_ETHERNET 0
// The web server (#615) listens on 127.0.0.1 in the normal image too.
#if defined(KOS_RING3_LOOPBACK_TEST) || defined(KOS_USER_TCP_SERVER)
#define LWIP_NETIF_LOOPBACK 1
#define LWIP_HAVE_LOOPIF 1
#define LWIP_SINGLE_NETIF 0
#define LWIP_LOOPBACK_MAX_PBUFS 8
#else
#define LWIP_NETIF_LOOPBACK 0
#define LWIP_HAVE_LOOPIF 0
#define LWIP_SINGLE_NETIF 1
#endif
// Opt-in measurement only: leave allocation sizes and TCP timers unchanged.
#if defined(KOS_TCP_MEMORY_TEST) || defined(KOS_RING3_TCP_MEMORY_TEST)
#define LWIP_STATS 1
#define MEM_STATS 1
#define MEMP_STATS 1
#else
#define LWIP_STATS 0
#endif
#define LWIP_NOASSERT_ON_ERROR 1
#define IP_FORWARD 0
#define IP_REASSEMBLY 0
#define IP_FRAG 0
#define IP_OPTIONS_ALLOWED 0

#define MEM_ALIGNMENT 4
#ifdef KOS_USER_TCP_SERVER
// The server's four streams (tcp_server::StreamSlots: accepted and loopback
// client ends) and its four connections waiting for ACCEPT (Backlog)
// beside the browser's and Portcheck's two, and their TIME_WAIT PCBs
// (lwIP reuses the oldest of those first); loopback segments come from the heap.
#define MEM_SIZE (48 * 1024)
#define MEMP_NUM_TCP_PCB 12
#define MEMP_NUM_TCP_SEG 32
#define PBUF_POOL_SIZE 16
#else
#define MEM_SIZE (24 * 1024)
#define MEMP_NUM_TCP_PCB 4
#define MEMP_NUM_TCP_SEG 16
#define PBUF_POOL_SIZE 8
#endif
#define MEMP_NUM_TCP_PCB_LISTEN 2
#ifdef KOS_USER_TCP_SERVER
// The server's listener sets SOF_REUSEADDR: a restart may bind its port
// while connections it closed first wait in TIME_WAIT (2 MSL). lwIP still
// refuses a second listener on the same address and port.
#define SO_REUSE 1
#endif
#define PBUF_POOL_BUFSIZE 1536
#define TCP_MSS 1460
#define TCP_WND (2 * TCP_MSS)
#ifdef KOS_TCP_SERVER_TEST
#define TCP_LISTEN_BACKLOG 1
#endif
#define TCP_SND_BUF (2 * TCP_MSS)
#define TCP_QUEUE_OOSEQ 0

// KOs verifies and emits the IPv4 header checksum; lwIP handles TCP checksums.
#define CHECKSUM_CHECK_IP 0
#define CHECKSUM_GEN_IP 0

#ifdef KOS_USER_NET_PRIVATE
// The client worker reserves random material before tcp_connect. There is
// no passive endpoint in this profile and no deterministic ISN fallback.
#ifdef __cplusplus
extern "C" {
#endif
unsigned int kos_lwip_private_isn(void);
#ifdef __cplusplus
}
#endif
#define LWIP_HOOK_TCP_ISN(local_ip, local_port, remote_ip, remote_port) kos_lwip_private_isn()
#endif
