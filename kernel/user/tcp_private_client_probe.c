#include <kos/user_tcp.h>
#include <kos/user_tcp_test.h>
#include <lib/libc/string.h>

#ifdef NET_WEB_PROBE
#define PORT 80u
#define PORT2 443u
#define DENIED_IP 0x7f000001u
#else
#define PORT 19000u
#define PORT2 19001u
#define DENIED_IP 0xc0000201u
#endif
#define PEER 0x0a000264u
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
static int foreign_denied(uint32_t other) {
    kos_user_tcp_result_t r;
    const uint8_t byte = 0;
    return other && kos_tcp_read(other, 0, 1) == KOS_SC_E_HANDLE &&
        kos_tcp_write(other, &byte, 1) == KOS_SC_E_HANDLE &&
        kos_tcp_poll(other, &r) == KOS_SC_E_HANDLE &&
        kos_tcp_close(other) == KOS_SC_E_HANDLE && kos_tcp_cancel(other) == KOS_SC_E_HANDLE;
}
static int finish(uint32_t h) {
    kos_user_tcp_result_t r;
    return !kos_tcp_close(h) && poll(h, &r) && !r.result && !r.count &&
        kos_tcp_cancel(h) == KOS_SC_E_HANDLE;
}
static int client(unsigned id) {
    if (kos_tcp_local_listen(PORT) != KOS_SC_E_OPERATION ||
        kos_tcp_connect_ipv4(DENIED_IP, PORT, 1000) != KOS_SC_E_ACCESS ||
        kos_tcp_connect_ipv4(PEER, PORT+2, 1000) != KOS_SC_E_ACCESS ||
        kos_tcp_connect_ipv4(PEER, PORT, 99) != KOS_SC_E_ARGUMENT) return 31;
    const int32_t h = kos_tcp_connect_ipv4(PEER, id ? PORT2 : PORT, 5000);
    kos_user_tcp_result_t r;
    if (h <= 0 || !poll(h, &r) || r.result || r.count) return 32;
    const uint32_t stream = (uint32_t)h;
    uint8_t hello[8];
    for (unsigned i = 0; i < 4; ++i) hello[i] = (uint8_t)(stream >> (8u*i));
    for (unsigned i = 0; i < 4; ++i) hello[4+i] = (uint8_t)(1u+i+id*16u);
    if (!write_all(stream, hello, sizeof(hello))) return 33;
    say("TCP CLIENT READY\n");
    if (!read_exact(stream, hello, sizeof(hello))) return 34;
    uint32_t other=0;
    for (unsigned i=0;i<4;++i) other |= (uint32_t)hello[i] << (8u*i);
    if (other == stream || !foreign_denied(other)) return 35;
    for (unsigned i=0;i<4;++i)
        if (hello[4+i] != (uint8_t)(121u+i+id*16u)) return 36;
    // The host intentionally sends nothing until it receives our next message.
    if (kos_tcp_read(stream, 200, 1) || !poll(stream, &r) ||
        r.result != KOS_SC_E_TIMEOUT || r.count) return 37;
    uint8_t bytes[64];
    for (unsigned i=0;i<sizeof(bytes);++i) bytes[i]=(uint8_t)(13u*i+id);
    if (!write_all(stream, bytes, sizeof(bytes)) || !read_exact(stream, bytes, sizeof(bytes))) return 38;
    for (unsigned i=0;i<sizeof(bytes);++i)
        if (bytes[i] != (uint8_t)((13u*i+id)^0xa5u)) return 39;
    const uint8_t ack=42;
    if (!write_all(stream,&ack,1) || !read_exact(stream,bytes,1) || bytes[0]!=43) return 40;
    if (id==0) {
        if (!finish(stream)) return 41;
    } else {
        if (kos_tcp_read(stream,5000,1) || kos_tcp_cancel(stream) ||
            kos_tcp_poll(stream,&r)!=KOS_SC_E_HANDLE) return 42;
    }
    say("TCP CLIENT PASS\n");
    return 0;
}
int main(int argc, char** argv) {
    if (argc!=2) return 1;
    if (call(KOS_SC_TEST_TCP_OPEN,100,0,0)!=KOS_SC_E_OPERATION ||
        call(KOS_SC_TEST_TCP_POLL,0,0,0)!=KOS_SC_E_OPERATION) return 2;
    if (!strcmp(argv[1],"deny")) {
        if (kos_tcp_connect_ipv4(PEER,PORT,1000)!=KOS_SC_E_ACCESS ||
            kos_tcp_cancel(1)!=KOS_SC_E_ACCESS) return 3;
        say("TCP NO GRANT PASS\n");
        return 0;
    }
    if (!strcmp(argv[1],"a")) return client(0);
    if (!strcmp(argv[1],"b")) return client(1);
    return 4;
}
