#include <net/private_tcp_client.hpp>
#include <cassert>
using namespace kos::net;
static_assert(PrivateClientLink(0x0a00024du,0xffffff00u,0x0a000202u));
static_assert(PrivateClientLink(0x0a00020fu,0xffffff00u,0x0a000202u));
static_assert(!PrivateClientLink(0x0a00024du,0xffff0000u,0x0a000202u));
static_assert(!PrivateClientLink(0xc0000201u,0xffffff00u,0x0a000202u));
static_assert(!PrivateClientLink(0x0a00024du,0xffffff00u,0x0a000201u));
static_assert(PrivateClientEndpoint(0x0a000264u,19000));
static_assert(PrivateClientEndpoint(0x0a000264u,19001));
static_assert(!PrivateClientEndpoint(0x0a000264u,19002));
static_assert(!PrivateClientEndpoint(0x7f000001u,19000));
static void address(uint8_t* b, uint32_t v) {
    for (unsigned i=0;i<4;i++) b[i]=uint8_t(v >> ((3-i)*8));
}
static void port(uint8_t* b, uint16_t v) { b[0]=uint8_t(v>>8); b[1]=uint8_t(v); }
int main() {
    constexpr uint32_t local=0x0a00024du, remote=0x0a000264u;
    uint8_t b[40]{};
    b[0]=0x45; b[9]=6; b[32]=0x50;
    port(b+2,40); address(b+12,local); address(b+16,remote);
    port(b+20,49152); port(b+22,19000);
    assert(PrivateClientPacket(b,40,local,true));
    assert(!PrivateClientPacket(b,40,local,false));
    assert(!PrivateClientPacket(b,39,local,true));
    port(b+22,19002); assert(!PrivateClientPacket(b,40,local,true));
    port(b+22,19001); assert(PrivateClientPacket(b,40,local,true));
    b[6]=0x20; assert(!PrivateClientPacket(b,40,local,true)); b[6]=0;
    b[32]=0x60; assert(!PrivateClientPacket(b,40,local,true)); b[32]=0x50;
    b[9]=17; assert(!PrivateClientPacket(b,40,local,true)); b[9]=6;
    address(b+12,remote); address(b+16,local); port(b+20,19001); port(b+22,49152);
    assert(PrivateClientPacket(b,40,local,false));
    assert(!PrivateClientPacket(b,40,local,true));
    address(b+12,0xc0000201u); assert(!PrivateClientPacket(b,40,local,false));
    address(b+12,remote); address(b+16,0x0a00020fu); assert(!PrivateClientPacket(b,40,local,false));
    assert(!PrivateClientPacket(nullptr,40,local,false));
}
