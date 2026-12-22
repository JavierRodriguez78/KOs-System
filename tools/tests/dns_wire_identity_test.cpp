#include <net/dns_wire_identity.hpp>
#include <cassert>
#include <cstdio>
using namespace kos::net::dns_wire;
static unsigned draws, candidate, status;
static int32_t deterministic(uint8_t* out, uint32_t n) {
    assert(n == 4);
    ++draws;
    if (status) return KOS_SC_E_AGAIN;
    out[0] = 0x34; out[1] = 0x12;
    out[2] = uint8_t(candidate); out[3] = uint8_t(candidate >> 8);
    return KOS_SC_OK;
}
int main() {
    Pool p;
    Identity out{99, 99};
    assert(p.Allocate(nullptr, out) == KOS_SC_E_UNAVAILABLE && out.port == 99);
    status = 1;
    assert(p.Allocate(deterministic, out) == KOS_SC_E_UNAVAILABLE && out.id == 99 && out.port == 99);
    status = 0;
    candidate = 65535; draws = 0;
    assert(p.Allocate(deterministic, out) == KOS_SC_E_CAPACITY && draws == MaxDraws && out.port == 99);
    candidate = 0;
    assert(p.Allocate(deterministic, out) == KOS_SC_OK && out.id == 0x1234 && out.port == FirstPort);
    candidate = PortCount; draws = 0;
    assert(p.Allocate(deterministic, out) == KOS_SC_E_CAPACITY && draws == MaxDraws && out.port == FirstPort);
    for (candidate = 1; candidate < PortCount; ++candidate)
        assert(p.Allocate(deterministic, out) == KOS_SC_OK && out.port == FirstPort + candidate);
    draws = 0;
    assert(p.Allocate(deterministic, out) == KOS_SC_E_CAPACITY && draws == 0);
    std::puts("DNS wire identity: unavailable, rejection, collision, nonreuse and exhaustion PASS");
}
