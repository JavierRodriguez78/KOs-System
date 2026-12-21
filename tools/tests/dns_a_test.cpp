#include <net/dns_a.hpp>
#include <cassert>
#include <cstdio>

int main() {
    using namespace kos::net::dns_a;
    constexpr uint8_t sample[] = {
        0x12,0x34,0x81,0x80,0,1,0,1,0,0,0,0,
        5,'r','o','u','t','e',4,'t','e','s','t',0,0,1,0,1,
        0xc0,12,0,1,0,1,0,0,0,60,0,4,192,0,2,9
    };
    uint8_t packet[sizeof sample]{};
    for (unsigned i=0; i<sizeof sample; ++i) packet[i] = sample[i];
    Name query{}, wrong{};
    uint32_t address = 0;
    Alias follow{};
    assert(Normalize("RoUtE.TEST.",11,query) && Normalize("other.test",10,wrong));
    assert(!Normalize("route..test",11,wrong));
    assert(!Normalize("-name.test",10,wrong));
    assert(!Normalize("name-.test",10,wrong));
    assert(Parse(packet,sizeof packet,0x1234,query,address,follow)==Result::Address && address==0xc0000209u);
    assert(Parse(packet,sizeof packet,1,query,address,follow)==Result::Ignore);
    assert(Normalize("other.test", 10, wrong));
    assert(Parse(packet,sizeof packet,0x1234,wrong,address,follow)==Result::Ignore);
    for (unsigned n=0; n<sizeof packet; ++n)
        assert(Parse(packet,n,0x1234,query,address,follow)!=Result::Address);
    packet[2] |= 2;
    assert(Parse(packet,sizeof packet,0x1234,query,address,follow)==Result::Truncated);
    packet[2] &= ~2u;
    packet[3] |= 3;
    assert(Parse(packet,sizeof packet,0x1234,query,address,follow)==Result::NxDomain);
    packet[3] &= ~3u;
    packet[29] = 28; // invalid compression self-reference
    assert(Parse(packet,sizeof packet,0x1234,query,address,follow)==Result::Invalid);
    uint8_t alias[] = {
        0x12,0x34,0x81,0x80,0,1,0,1,0,0,0,0,
        5,'r','o','u','t','e',4,'t','e','s','t',0,0,1,0,1,
        0xc0,12,0,5,0,1,0,0,0,60,0,8,5,'o','t','h','e','r',0xc0,18,
        0xc0,40,0,1,0,1,0,0,0,60,0,4,192,0,2,9
    };
    constexpr unsigned terminal_record = sizeof alias - 16;
    address = 0x12345678u;
    assert(Parse(alias,terminal_record,0x1234,query,address,follow)==Result::FollowAlias);
    assert(address==0x12345678u && follow.hops==1 && Same(follow.name,wrong));
    assert(Parse(alias,terminal_record,0x1234,query,address,follow,0)==Result::Invalid);
    alias[7] = 2;
    alias[terminal_record+1] = terminal_record - 8;
    assert(Parse(alias,sizeof alias,0x1234,query,address,follow)==Result::Address &&
           address==0xc0000209u);
    std::puts("DNS A: question binding, length bounds, status, compression and CNAME: PASS");
}
