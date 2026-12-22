#include <kos/user_tcp.h>
#include <kos/user_dns.h>
#include <kos/user_tcp_test.h>
#include <lib/libc/string.h>

#ifdef NET_WEB_PROBE
#define PORT 80u
#define PORT2 443u
#define PEER 0xc633642au
#define NAME "web.example.net"
#define ROUTE_NAME "blocked.example.net"
#define MISSING_NAME "missing.example.net"
#define BLOCKED_IP 0x7f000001u
#else
#define PORT 19000u
#define PORT2 19001u
#define PEER 0x0a000264u
#define NAME "tcp.test"
#define ROUTE_NAME "route.test"
#define MISSING_NAME "missing.test"
#define BLOCKED_IP 0xc0000209u
#endif
static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static void say(const char* line) {
    call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(uintptr_t)line, strlen(line));
}
static void pause(void) { (void)call(KOS_SC_SLEEP_TICKS, 1, 0, 0); }
static int poll(uint32_t h, kos_user_tcp_result_t* reply) {
    for (unsigned attempt = 0; attempt < 800; ++attempt) {
        const int32_t rc = kos_tcp_poll(h, reply);
        if (rc != KOS_SC_E_AGAIN) return rc == KOS_SC_OK;
        pause();
    }
    return 0;
}
static int read_exact(uint32_t h, void* out, unsigned count) {
    uint8_t* bytes = out;
    kos_user_tcp_result_t r;
    for (unsigned received = 0, timeouts = 0; received < count;) {
        if (kos_tcp_read(h, 5000, count - received) || !poll(h, &r)) return 0;
        if (r.result == KOS_SC_E_TIMEOUT && ++timeouts < 4) continue;
        if (r.result <= 0 || r.count != (uint32_t)r.result || r.count > count-received) return 0;
        for (unsigned i = 0; i < r.count; ++i) bytes[received++] = r.bytes[i];
    }
    return 1;
}
static int write_all(uint32_t h, const void* input, unsigned count) {
    const uint8_t* bytes = input;
    kos_user_tcp_result_t r;
    for (unsigned sent = 0, n = 0; sent < count && n < 100; ++n) {
        if (kos_tcp_write(h, bytes + sent, count - sent) || !poll(h, &r)) return 0;
        if (r.result == KOS_SC_E_AGAIN) { pause(); continue; }
        if (r.result <= 0 || r.count || (uint32_t)r.result > count-sent) return 0;
        sent += (unsigned)r.result;
        if (sent == count) return 1;
    }
    return 0;
}
static int finish(uint32_t h) {
    kos_user_tcp_result_t r;
    return !kos_tcp_close(h) && poll(h, &r) && !r.result && !r.count &&
        kos_tcp_cancel(h) == KOS_SC_E_HANDLE;
}
static int32_t dns_start(const char* name) {
    return kos_user_dns_start(name, strlen(name), 5000);
}
static int resolve(const char* name, int32_t expected, uint32_t* address) {
    int32_t handle=dns_start(name);
    if(handle<=0) return 0;
    kos_user_dns_result_t r={77,0x12345678};
    for(unsigned n=0;n<800;++n) {
        int32_t rc=kos_user_dns_take(handle,&r);
        if(rc==KOS_SC_OK) {
            if(r.status!=expected || kos_user_dns_take(handle,&r)!=KOS_SC_E_HANDLE ||
               kos_user_dns_cancel(handle)!=KOS_SC_E_HANDLE) return 0;
            *address=r.ipv4;
            return 1;
        }
        if(rc!=KOS_SC_E_AGAIN || r.status!=77 || r.ipv4!=0x12345678) return 0;
        pause();
    }
    return 0;
}
static int transfer(uint32_t address,unsigned id) {
    int32_t h=kos_tcp_connect_ipv4(address,id ? PORT2 : PORT,5000);
    kos_user_tcp_result_t r;
    if(h<=0) { say("NET CONNECT REJECTED\n"); return 0; }
    if(!poll(h,&r)) { say("NET CONNECT POLL FAILED\n"); return 0; }
    if(r.result || r.count) { say("NET CONNECT COMPLETION FAILED\n"); return 0; }
    uint8_t bytes[64];
    for(unsigned i=0;i<sizeof(bytes);++i) bytes[i]=(uint8_t)(13u*i+id);
    if(!write_all(h,bytes,sizeof(bytes))) { say("NET WRITE FAILED\n"); return 0; }
    if(!read_exact(h,bytes,sizeof(bytes))) { say("NET READ FAILED\n"); return 0; }
    for(unsigned i=0;i<sizeof(bytes);++i)
        if(bytes[i]!=(uint8_t)((13u*i+id)^0xa5u)) return 0;
    if(id==0) return finish(h);
    if(kos_tcp_read(h,5000,1) || kos_tcp_cancel(h) ||
       kos_tcp_poll(h,&r)!=KOS_SC_E_HANDLE) return 0;
    // The worker abort is asynchronous: give it time to retire the PCB.
    for(unsigned n=0;n<40;++n) pause();
    return 1;
}
int main(int argc,char** argv) {
    if(argc!=2) return 1;
    kos_user_dns_result_t r={77,0x12345678};
    if(call(KOS_SC_TEST_TCP_OPEN,100,0,0)!=KOS_SC_E_OPERATION ||
       call(KOS_SC_DNS_POLL,1,(uint32_t)(uintptr_t)&r,0)!=KOS_SC_E_OPERATION) return 2;
    if(!strcmp(argv[1],"deny")) {
        if(dns_start(NAME)!=KOS_SC_E_ACCESS ||
           kos_tcp_connect_ipv4(PEER,PORT,1000)!=KOS_SC_E_ACCESS) return 3;
        say("NET NO GRANT PASS\n");
        return 0;
    }
    if(!strcmp(argv[1],"noseed")) {
        if(dns_start(NAME)!=KOS_SC_E_UNAVAILABLE) return 4;
        // Repeat beyond mailbox capacity to prove failed connects release slots.
        for(unsigned n=0;n<6;++n) {
            int32_t h=kos_tcp_connect_ipv4(PEER,PORT,1000);
            kos_user_tcp_result_t reply;
            if(h<=0 || !poll(h,&reply) ||
               reply.result!=KOS_SC_E_UNAVAILABLE || reply.count ||
               kos_tcp_cancel(h)!=KOS_SC_E_HANDLE) return 12;
            for(unsigned tick=0;tick<10;++tick) pause();
        }
        say("NET NO SEED PASS\n");
        return 0;
    }
    uint32_t ip=0;
    if(!strcmp(argv[1],"dns-only")) {
        if(kos_tcp_connect_ipv4(PEER,PORT,1000)!=KOS_SC_E_ACCESS ||
           !resolve(NAME,KOS_SC_OK,&ip) || ip!=PEER) return 5;
        say("NET DNS ONLY PASS\n");
        return 0;
    }
    if(!strcmp(argv[1],"tcp-only")) {
        if(dns_start(NAME)!=KOS_SC_E_ACCESS) { say("NET TCP ONLY DNS DENIAL FAILED\n"); return 6; }
        if(!transfer(PEER,0)) return 6;
        say("NET TCP ONLY PASS\n");
        return 0;
    }
    if(!strcmp(argv[1],"both")) {
#ifdef NET_WEB_PROBE
        if(kos_tcp_connect_ipv4(PEER,22,1000)!=KOS_SC_E_ACCESS ||
           kos_tcp_connect_ipv4(0xe0000001u,PORT,1000)!=KOS_SC_E_ACCESS ||
           kos_tcp_connect_ipv4(0x0a0002ffu,PORT,1000)!=KOS_SC_E_ACCESS ||
           kos_tcp_connect_ipv4(0x0a00024du,PORT,1000)!=KOS_SC_E_ACCESS ||
           dns_start("bad..example.net")!=KOS_SC_E_ARGUMENT ||
           kos_tcp_local_listen(PORT)!=KOS_SC_E_OPERATION) return 7;
        if(!resolve("truncated.example.net",KOS_SC_E_TOO_LONG,&ip) || ip) return 13;
        if(!resolve("alias.example.net",KOS_SC_OK,&ip) || ip!=PEER) return 15;
        int32_t slow=dns_start("slow.example.net");
        if(slow<=0 || kos_user_dns_take(slow,&r)!=KOS_SC_E_AGAIN ||
           kos_user_dns_cancel(slow)!=KOS_SC_OK ||
           kos_user_dns_take(slow,&r)!=KOS_SC_E_HANDLE) return 14;
#else
        if(dns_start("example.invalid")!=KOS_SC_E_ACCESS ||
           kos_tcp_local_listen(PORT)!=KOS_SC_E_OPERATION) return 7;
#endif
        if(!resolve(ROUTE_NAME,KOS_SC_OK,&ip) || ip!=BLOCKED_IP ||
           kos_tcp_connect_ipv4(ip,PORT,1000)!=KOS_SC_E_ACCESS) return 8;
        if(!resolve(MISSING_NAME,KOS_SC_E_NOT_FOUND,&ip) || ip) return 9;
        if(!resolve(NAME,KOS_SC_OK,&ip) || ip!=PEER || !transfer(ip,1)) return 10;
        say("NET DNS TCP PASS\n");
        return 0;
    }
    return 11;
}
