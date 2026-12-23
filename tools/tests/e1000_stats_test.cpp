#include <lib/e1000_stats_snapshot.hpp>
#include "../../kernel/user/net_diag_format.h"
#include <cassert>
#include <cstdio>
#include <cstring>

struct Health {
    uint32_t generation, link_down, link_up, tx_unavailable;
    uint32_t watchdog, resets, reset_failures, tx_canceled;
    bool online;
    uintptr_t internal_pointer;
};
struct Tx {uint32_t queued,reclaimed,full,invalid,errors,pending;uintptr_t dma;};
struct Rx {uint32_t delivered,bad_length,descriptor_error,fragmented,processed,ring_pressure,missed;uintptr_t dma;};
static char output[1024];
static unsigned used;
static int capture(const char* line, unsigned size) {
    assert(size <= 128 && used+size < sizeof(output));
    memcpy(output+used,line,size); used+=size; output[used]=0; return 1;
}
int main() {
    constexpr Health h{1,2,3,4,5,6,7,8,true,0xdeadbeef};
    constexpr Tx tx{9,10,11,12,13,14,0xc001cafe};
    constexpr Rx rx{15,16,17,18,19,20,0xffffffffu,0xe0000000};
    constexpr auto active=kos::lib::MakeE1000Stats(true,h,tx,rx);
    constexpr auto inactive=kos::lib::MakeE1000Stats(false,h,tx,rx);
    static_assert(active.size==100 && active.version==1 && active.flags==3 && !active.reserved);
    static_assert(active.generation==1 && active.link_down==2 && active.link_up==3);
    static_assert(active.tx_unavailable==4 && active.watchdog==5 && active.resets==6);
    static_assert(active.reset_failures==7 && active.tx_canceled==8);
    static_assert(active.tx_queued==9 && active.tx_reclaimed==10 && active.tx_full==11);
    static_assert(active.tx_invalid==12 && active.tx_errors==13 && active.tx_pending==14);
    static_assert(active.rx_delivered==15 && active.rx_bad_length==16 && active.rx_descriptor_error==17);
    static_assert(active.rx_fragmented==18 && active.rx_processed==19 && active.rx_ring_pressure==20 && active.rx_missed==0xffffffffu);
    static_assert(inactive.size==100 && inactive.version==1 && !inactive.flags);
    const auto* raw=reinterpret_cast<const unsigned char*>(&inactive);
    for (unsigned i=8;i<sizeof(inactive);++i) assert(!raw[i]);
    assert(net_diag_render(&active,0,capture));
    assert(strstr(output,"TX queued=9 complete=10 pending=14 full=11 invalid=12 errors=13 unavailable=4 canceled=8"));
    assert(strstr(output,"RX delivered=15 descriptors=19 length=16 errors=17 fragments=18 pressure=20 missed=4294967295"));
    assert(strstr(output,"Recovery watchdog=5 reset=6 failed=7\n"));
    assert(!strstr(output,"deadbeef") && !strstr(output,"0x"));
    used=0;assert(net_diag_render(&active,1,capture));
    assert(strstr(output,"redacted software counters only") && !strstr(output,"TX queued"));
    used=0;assert(net_diag_render(&inactive,0,capture) && strcmp(output,"netstats: e1000 inactive\n")==0);
    used=0;assert(net_diag_render(&inactive,1,capture) && strcmp(output,"rxsnap: e1000 inactive\n")==0);
    auto bad=active;bad.flags=2;assert(!net_diag_valid(&bad));bad=active;bad.reserved=1;assert(!net_diag_valid(&bad));
    puts("E1000 snapshot projection/ABI, inactive zeroing and redacted rendering: PASS");
}
