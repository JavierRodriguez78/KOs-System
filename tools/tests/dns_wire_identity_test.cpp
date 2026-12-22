#include <net/dns_wire_identity.hpp>
#include <cassert>
#include <cstdio>
using namespace kos::net::dns_wire;
static unsigned draws, candidate, status, id_word = 0x1234;
static int32_t deterministic(uint8_t* out, uint32_t n) {
    assert(n == 4);
    ++draws;
    if (status) return KOS_SC_E_AGAIN;
    out[0] = uint8_t(id_word); out[1] = uint8_t(id_word >> 8);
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

    TimedPool web;
    constexpr uint64_t now = 100000;
    candidate = 0;
    assert(web.Allocate(nullptr, now, out) == KOS_SC_E_UNAVAILABLE);
    assert(web.Allocate(deterministic, now, out) == KOS_SC_OK && out.port == FirstPort);
    const auto old_id = out.id;
    assert(web.Allocate(deterministic, now + 1, out) == KOS_SC_E_CAPACITY);
    web.Retire(FirstPort, now + 1);
    assert(web.Allocate(deterministic, now + TimedPool::QuarantineUs, out) == KOS_SC_E_CAPACITY);
    id_word++;
    assert(web.Allocate(deterministic, now + 1 + TimedPool::QuarantineUs, out) == KOS_SC_OK &&
           out.port == FirstPort && out.id != old_id);
    for (candidate = 1; candidate < 128; ++candidate)
        assert(web.Allocate(deterministic, now + 1 + TimedPool::QuarantineUs, out) == KOS_SC_OK);
    assert(web.Allocate(deterministic, now + 1 + TimedPool::QuarantineUs, out) == KOS_SC_E_CAPACITY);
    for (candidate = 0; candidate < 128; ++candidate)
        web.Retire(FirstPort + candidate, now + 2 + TimedPool::QuarantineUs);
    candidate = 0;
    assert(web.Allocate(deterministic, now + 2 + 2 * TimedPool::QuarantineUs, out) == KOS_SC_OK);
    // More than the old boot-wide limit without reusing any live identity.
    for (unsigned i = 0; i < PortCount + 1; ++i) {
        const auto tick = now + 3 + (3ull + i) * TimedPool::QuarantineUs;
        web.Retire(out.port, tick - TimedPool::QuarantineUs);
        ++id_word;
        assert(web.Allocate(deterministic, tick, out) == KOS_SC_OK);
    }
    std::puts("DNS web identity: bounded active/quarantine slots and reuse across boot limit PASS");
}
