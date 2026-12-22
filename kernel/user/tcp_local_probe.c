#include <kos/user_tcp.h>
#include <kos/user_tcp_test.h>
#include <lib/libc/string.h>

#define PORT 19010u
#define LOCALHOST 0x7f000001u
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
    for (unsigned received = 0; received < count;) {
        if (kos_tcp_read(h, 5000, count - received) || !poll(h, &r) ||
            r.result <= 0 || r.count != (uint32_t)r.result || r.count > count-received)
            return 0;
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
static int server(void) {
    if (kos_tcp_local_connect(LOCALHOST, PORT, 1000) != KOS_SC_E_ACCESS ||
        kos_tcp_local_listen(PORT+1) != KOS_SC_E_ACCESS) return 11;
    int32_t listener = KOS_SC_E_AGAIN;
    for (unsigned n = 0; n < 100 && listener == KOS_SC_E_AGAIN; ++n) {
        listener = kos_tcp_local_listen(PORT);
        if (listener == KOS_SC_E_AGAIN) pause();
    }
    kos_user_tcp_result_t r;
    if (listener <= 0 || !poll(listener, &r) || r.result) return 12;
    if (kos_tcp_local_listen(PORT) != KOS_SC_E_EXISTS) return 13;
    say("TCP SERVER READY\n");
    uint32_t stream = 0;
    for (unsigned n = 0; n < 5 && !stream; ++n) {
        if (kos_tcp_local_accept(listener, 5000) || !poll(listener, &r)) return 14;
        if (r.result > 0) stream = r.result;
        else if (r.result != KOS_SC_E_TIMEOUT) return 15;
    }
    uint32_t peer = 0;
    if (!stream || !read_exact(stream, &peer, sizeof(peer)) || peer == stream ||
        !foreign_denied(peer) || !write_all(stream, &stream, sizeof(stream))) return 16;
    uint8_t bytes[64];
    if (!read_exact(stream, bytes, sizeof(bytes))) return 17;
    for (unsigned i = 0; i < sizeof(bytes); ++i) {
        if (bytes[i] != (uint8_t)(i * 13u)) return 18;
        bytes[i] ^= 0xa5;
    }
    if (!write_all(stream, bytes, sizeof(bytes))) return 19;
    uint8_t done;
    if (!read_exact(stream, &done, 1) || done != 'S' ||
        kos_tcp_read(stream, 5000, 1) || !poll(stream, &r) || r.result || r.count ||
        !finish(listener)) return 20;
    // Exit intentionally leaves accepted stream to the owner cleanup path.
    say("TCP SERVER PASS\n");
    return 0;
}
static int client(void) {
    if (kos_tcp_local_listen(PORT) != KOS_SC_E_ACCESS ||
        kos_tcp_local_connect(0xc0000201u, PORT, 1000) != KOS_SC_E_ACCESS ||
        kos_tcp_local_connect(LOCALHOST, PORT+1, 1000) != KOS_SC_E_ACCESS) return 31;
    const int32_t h = kos_tcp_local_connect(LOCALHOST, PORT, 5000);
    kos_user_tcp_result_t r;
    if (h <= 0 || !poll(h, &r) || r.result) return 32;
    const uint32_t stream = (uint32_t)h;
    uint32_t peer;
    if (!write_all(stream, &stream, sizeof(stream)) || !read_exact(stream, &peer, sizeof(peer)) ||
        peer == stream || !foreign_denied(peer)) return 33;
    uint8_t bytes[64];
    for (unsigned i = 0; i < sizeof(bytes); ++i) bytes[i] = (uint8_t)(13u*i);
    if (!write_all(stream, bytes, sizeof(bytes)) || !read_exact(stream, bytes, sizeof(bytes))) return 34;
    for (unsigned i = 0; i < sizeof(bytes); ++i)
        if (bytes[i] != (uint8_t)((uint8_t)(13u*i) ^ 0xa5u)) return 35;
    const uint8_t done = 'S';
    if (!write_all(stream, &done, 1) || !finish(stream)) return 36;
    say("TCP CLIENT PASS\n");
    return 0;
}
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    if (call(KOS_SC_TEST_TCP_OPEN, 100, 0, 0) != KOS_SC_E_OPERATION ||
        call(KOS_SC_TEST_TCP_LISTEN, 0, 0, 0) != KOS_SC_E_OPERATION) return 2;
    if (!strcmp(argv[1], "deny")) {
        if (kos_tcp_local_listen(PORT) != KOS_SC_E_ACCESS ||
            kos_tcp_local_connect(LOCALHOST, PORT, 1000) != KOS_SC_E_ACCESS) return 3;
        say("TCP NO GRANT PASS\n");
        return 0;
    }
    if (!strcmp(argv[1], "server")) return server();
    if (!strcmp(argv[1], "client")) return client();
    return 4;
}
