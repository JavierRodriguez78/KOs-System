#pragma once
#include <common/types.hpp>

#ifdef KOS_TCP_LWIP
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
}
#endif
