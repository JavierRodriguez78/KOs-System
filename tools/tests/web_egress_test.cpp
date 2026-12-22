#include <net/web_egress.hpp>
using namespace kos::net;
constexpr uint32_t local = 0x0a00024du, mask = 0xffffff00u, gateway = 0x0a000202u;
constexpr uint32_t remote = 0xc633642au, resolver = 0xc0000235u;
static_assert(WebLink(local, mask, gateway));
static_assert(WebRoute(resolver, local, mask, gateway));
static_assert(WebEndpoint(remote, 80, local, mask, gateway));
static_assert(WebEndpoint(remote, 443, local, mask, gateway));
static_assert(!WebEndpoint(remote, 22, local, mask, gateway));
static_assert(WebEndpoint(0x0a000264u, 443, local, mask, 0));
static_assert(!WebEndpoint(remote, 443, local, mask, 0));
static_assert(!WebRoute(local, local, mask, gateway));
static_assert(!WebRoute(0x0a000200u, local, mask, gateway));
static_assert(!WebRoute(0x0a0002ffu, local, mask, gateway));
static_assert(!WebRoute(0x7f000001u, local, mask, gateway));
static_assert(!WebRoute(0xa9fe0001u, local, mask, gateway));
static_assert(!WebRoute(0xe0000001u, local, mask, gateway));
static_assert(!WebRoute(0xffffffffu, local, mask, gateway));
static_assert(!WebRoute(0, local, mask, gateway));
static_assert(!WebLink(local, 0xff00ff00u, gateway));
static_assert(!WebLink(local, mask, remote));
static_assert(!WebLink(local, mask, local));
constexpr bool packet_checks() {
    uint8_t b[40]{};
    b[0]=0x45; b[3]=40; b[9]=6; b[32]=0x50;
    b[12]=10; b[14]=2; b[15]=77;
    b[16]=198; b[17]=51; b[18]=100; b[19]=42;
    b[20]=192; b[23]=80;
    if (!WebPacket(b, 40, local, mask, gateway, true)) return false;
    if (WebPacket(b, 40, local, mask, gateway, false)) return false;
    b[20]=191;
    if (WebPacket(b, 40, local, mask, gateway, true)) return false;
    b[20]=192; b[6]=0x20;
    if (WebPacket(b, 40, local, mask, gateway, true)) return false;
    b[6]=0; b[32]=0x60;
    if (WebPacket(b, 40, local, mask, gateway, true)) return false;
    b[32]=0x50; b[23]=22;
    if (WebPacket(b, 40, local, mask, gateway, true)) return false;
    b[23]=80;
    for (unsigned i=0;i<4;++i) {
        auto v=b[12+i]; b[12+i]=b[16+i]; b[16+i]=v;
    }
    b[20]=0; b[21]=80; b[22]=192; b[23]=0;
    return WebPacket(b, 40, local, mask, gateway, false) &&
        !WebPacket(b, 39, local, mask, gateway, false);
}
static_assert(packet_checks());
