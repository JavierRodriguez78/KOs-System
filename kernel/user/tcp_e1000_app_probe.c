#include <kos/user_tcp.h>
#include <kos/user_tcp_test.h>
#include <lib/libc/string.h>

#define PORT 19010u
#define ROUNDS 16u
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
static int finish(uint32_t h) {
    kos_user_tcp_result_t r;
    return !kos_tcp_close(h) && poll(h, &r) && !r.result && !r.count &&
        kos_tcp_cancel(h) == KOS_SC_E_HANDLE;
}

static int32_t open_listener(void) {
    int32_t h = KOS_SC_E_AGAIN;
    for (unsigned n = 0; n < 100 && h == KOS_SC_E_AGAIN; ++n) {
        h = kos_tcp_local_listen(PORT);
        if (h == KOS_SC_E_AGAIN) pause();
    }
    kos_user_tcp_result_t reply;
    if (h <= 0 || !poll(h, &reply) || reply.result || reply.count)
        return KOS_SC_E_IO;
    return h;
}
static int echo_stream(uint32_t stream) {
    uint8_t bytes[512], marker;
    if (!read_exact(stream, &marker, 1) || marker != 'Q') return 0;
    marker = 'R';
    if (!write_all(stream, &marker, 1)) return 0;
    for (unsigned round = 0; round < ROUNDS; ++round) {
        if (!read_exact(stream, bytes, sizeof(bytes))) return 0;
        for (unsigned pos = 0; pos < sizeof(bytes); ++pos) {
            if (bytes[pos] != (uint8_t)(round * 19u + pos * 13u + (pos >> 8))) return 0;
            bytes[pos] ^= 0xa5;
        }
        if (!write_all(stream, bytes, sizeof(bytes))) return 0;
    }
    return read_exact(stream, &marker, 1) && marker == 'S';
}
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    if (call(KOS_SC_TEST_TCP_OPEN, 100, 0, 0) != KOS_SC_E_OPERATION ||
        call(KOS_SC_TEST_TCP_LISTEN, 0, 0, 0) != KOS_SC_E_OPERATION ||
        kos_tcp_local_connect(0x0a000202u, PORT, 1000) != KOS_SC_E_OPERATION) return 2;
    if (!strcmp(argv[1], "deny")) {
        if (kos_tcp_local_listen(PORT) != KOS_SC_E_ACCESS) return 3;
        say("TCP NO GRANT PASS\n");
        return 0;
    }
    if (kos_tcp_local_listen(PORT + 1) != KOS_SC_E_ACCESS) return 4;
    if (!strcmp(argv[1], "wronglink")) {
        if (kos_tcp_local_listen(PORT) != KOS_SC_E_UNAVAILABLE) return 5;
        say("TCP LINK DENIED PASS\n");
        return 0;
    }
    int32_t listener = open_listener();
    if (listener <= 0 || kos_tcp_local_listen(PORT) != KOS_SC_E_EXISTS) return 6;
    kos_user_tcp_result_t r;
    if (!strcmp(argv[1], "cancel")) {
        if (kos_tcp_local_accept(listener, 150) || !poll(listener, &r) ||
            r.result != KOS_SC_E_TIMEOUT || r.count ||
            kos_tcp_local_accept(listener, 5000) ||
            kos_tcp_cancel(listener) != KOS_SC_OK ||
            kos_tcp_poll(listener, &r) != KOS_SC_E_HANDLE) return 7;
        say("TCP CANCEL PASS\n");
        return 0;
    }
    if (!strcmp(argv[1], "abandon")) {
        say("TCP EXIT READY\n");
        if (kos_tcp_local_accept(listener, 5000) || !poll(listener, &r) || r.result <= 0) return 14;
        const uint32_t stream = (uint32_t)r.result;
        uint8_t marker;
        if (!read_exact(stream, &marker, 1) || marker != 'Q') return 15;
        // The application exits with both live handles: the reaper must
        // close the listener and abort the accepted stream.
        say("TCP OWNER EXIT PASS\n");
        return 0;
    }
    if (strcmp(argv[1], "server")) return 8;
    for (unsigned session = 0; session < 2; ++session) {
        say(session ? "TCP SECOND READY\n" : "TCP FIRST READY\n");
        uint32_t stream = 0;
        for (unsigned n = 0; n < 5 && !stream; ++n) {
            if (kos_tcp_local_accept(listener, 5000) || !poll(listener, &r)) return 9;
            if (r.result > 0) stream = r.result;
            else if (r.result != KOS_SC_E_TIMEOUT) return 10;
        }
        if (!stream || !echo_stream(stream)) return 11;
        if (!session) {
            if (kos_tcp_cancel(stream) != KOS_SC_OK ||
                kos_tcp_poll(stream, &r) != KOS_SC_E_HANDLE) return 12;
        } else {
            // Listener lifetime is independent of the established stream.
            if (!finish(listener) || kos_tcp_read(stream, 5000, 1) ||
                !poll(stream, &r) || r.result || r.count || !finish(stream)) return 13;
        }
    }
    say("TCP E1000 APP PASS\n");
    return 0;
}
