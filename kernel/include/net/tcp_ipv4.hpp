#pragma once
#include <common/types.hpp>
#ifdef KOS_TCP_SS_TEST
#include <kos/user_tcp_inventory.h>
#endif

#ifdef KOS_TCP_LWIP
#ifdef KOS_TCP_MAILBOX_TEST
#include <net/user_tcp_mailbox.hpp>
#endif
namespace kos::net::tcp_ipv4 {
using namespace kos::common;

struct Link {
    uint32_t ip, mask, gateway, generation;
    uint8_t mac[6];
};

// The existing netstack owns interface configuration and the ARP cache.
Link ReadLink();
enum class SendResult { Sent, Retry, NoRoute };
SendResult Transmit(const Link& link, uint32_t destination, const uint8_t* ip,
                    uint16_t len, bool request_arp);

// Called with a borrowed packet from IPv4 RX; copies only, never runs lwIP.
void Enqueue(uint32_t generation, const uint8_t* ip, uint16_t len);
void StartWorker();
#ifdef KOS_RING3_TCP_MEMORY_TEST
// Kernel-only diagnostic for the isolated guest pair.
void RequestRing3MemoryReport();
#endif
#ifdef KOS_TCP_SS_TEST
kos_user_tcp_inventory_t ReadInventory(uint32_t uid);
#endif
#ifdef KOS_TCP_MAILBOX_TEST
// Kernel-only bridge for the private QEMU fixture. No user ABI yet.
#ifdef KOS_RING3_LOOPBACK_PAIR_TEST
int32_t OpenMailboxLoopback(uint32_t owner, uint32_t address, uint32_t port,
                            uint32_t timeout_ms, uint32_t uid);
#elif defined(KOS_USER_TCP_CLIENT)
// ipinfo's RDAP (#444): port 443 of a server its launcher chose
int32_t OpenMailboxIpinfo(uint32_t owner, uint32_t address, uint32_t timeout_ms, uint32_t uid);
// KOs Browser (#171): port 80 or 443 of a public address (BrowserEndpoint)
int32_t OpenMailboxBrowser(uint32_t owner, uint32_t address, uint32_t port, uint32_t timeout_ms, uint32_t uid);
int32_t OpenMailboxPrivateClient(uint32_t owner, uint32_t address, uint32_t port,
                                uint32_t timeout_ms, uint32_t uid);
#ifdef KOS_USER_PORTCHECK
// ipinfo's WHOIS (RFC 3912, #444), for the kernel's ipinfo launcher only:
// sends `query` (with its CRLF) to port 43 of `server`, a public address
// (WhoisEndpoint), and reads the answer into out until the server closes,
// `cap` bytes or `timeout_ms`. Blocks the calling kernel thread; `caller`
// is its task id (one exchange per caller at a time). Returns the bytes
// read, or a negative KOS_SC_E_* when none came.
int32_t WhoisExchange(uint32_t caller, uint32_t server, const char* query, uint8_t* out,
                      uint32_t cap, uint32_t timeout_ms);
#endif
#else
uint32_t OpenMailboxPeer(uint32_t owner, unsigned peer, uint16_t timeout_ms, uint32_t uid = 0xffffffffu);
#endif
inline constexpr uint16_t FixturePassivePort = 19010;
#ifdef KOS_RING3_PASSIVE_TEST
// Positive pending handle, or a signed KOS_SC_E_* result.
int32_t OpenMailboxListener(uint32_t owner, uint32_t uid, uint32_t port);
#endif
#ifdef KOS_USER_TCP_SERVER
// The web server role (#615), in its own mailbox. LISTEN: 127.0.0.1, the
// interface's address or 0.0.0.0 (tcp_server::AuthorizeListen decides by
// UID); positive pending handle or a KOS_SC_E_* result. CONNECT: only
// 127.0.0.1 and the port of the role's own live listener.
int32_t OpenServerListener(uint32_t owner, uint32_t uid, uint32_t address, uint32_t port);
int32_t OpenServerConnect(uint32_t owner, uint32_t address, uint32_t port, uint32_t timeout_ms,
                          uint32_t uid);
bool SubmitServer(uint32_t owner, uint32_t handle, const UserTcpCommand& command);
int32_t PollServer(uint32_t owner, uint32_t handle, UserTcpReply& reply, uint32_t& ticket);
bool AcknowledgeServer(uint32_t owner, uint32_t handle, uint32_t ticket);
bool CancelServer(uint32_t owner, uint32_t handle);
#endif
bool SubmitMailbox(uint32_t owner, uint32_t handle, const UserTcpMailbox::Command& command);
bool PeekMailbox(uint32_t owner, uint32_t handle, UserTcpMailbox::Reply& reply, uint32_t& ticket);
#ifdef KOS_RING3_TCP_TEST
int32_t PollUserMailbox(uint32_t owner, uint32_t handle, UserTcpMailbox::Reply& reply, uint32_t& ticket);
#endif
bool AcknowledgeMailbox(uint32_t owner, uint32_t handle, uint32_t ticket);
bool CancelMailbox(uint32_t owner, uint32_t handle);
void ReleaseMailboxOwner(uint32_t owner);
#endif
}
#endif
