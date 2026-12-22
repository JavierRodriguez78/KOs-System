#include <kos/user_dns.h>
#include <lib/libc/string.h>

static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static void say(const char* line) {
    (void)call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(uintptr_t)line, strlen(line));
}
static int32_t start(const char* name) {
    return kos_user_dns_start(name, strlen(name), 5000);
}
static int take(uint32_t handle, int32_t expected, uint32_t ipv4) {
    kos_user_dns_result_t r = {77, 0x12345678u};
    for (unsigned n = 0; n < 650; ++n) {
        const int32_t rc = kos_user_dns_take(handle, &r);
        if (rc == KOS_SC_OK)
            return r.status == expected && r.ipv4 == ipv4 &&
                kos_user_dns_take(handle, &r) == KOS_SC_E_HANDLE &&
                kos_user_dns_cancel(handle) == KOS_SC_E_HANDLE;
        if (rc != KOS_SC_E_AGAIN || r.status != 77 || r.ipv4 != 0x12345678u) return 0;
        (void)call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
    return 0;
}
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    kos_user_dns_result_t r = {77, 0x12345678u};
    if (!strcmp(argv[1], "deny")) {
        if (start("route.test") != KOS_SC_E_ACCESS ||
            kos_user_dns_take(1, &r) != KOS_SC_E_ACCESS ||
            kos_user_dns_cancel(1) != KOS_SC_E_ACCESS) return 2;
        say("DNS NO GRANT PASS\n");
        return 0;
    }
    if (start("example.invalid") != KOS_SC_E_ACCESS) return 3;
    if (call(KOS_SC_DNS_POLL, 1, (uint32_t)(uintptr_t)&r, 0) != KOS_SC_E_OPERATION) return 4;
    if (!strcmp(argv[1], "noseed")) {
        if (start("route.test") != KOS_SC_E_UNAVAILABLE) return 5;
        say("DNS NO SEED PASS\n");
        return 0;
    }
    if (!strcmp(argv[1], "first")) {
        const int32_t h = start("slow.test");
        if (h != 1) return 6;
        // Hold one live request across terminal switches, including its
        // deadline if the host is slow. Foreign access must still fail.
        for (unsigned n = 0; n < 50; ++n) {
            if (kos_user_dns_take(h, &r) != KOS_SC_E_AGAIN ||
                r.status != 77 || r.ipv4 != 0x12345678u) return 6;
            (void)call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
        }
        say("DNS FIRST READY\n");
        int32_t key = KOS_SC_E_AGAIN;
        for (unsigned n = 0; n < 3000 && key != 'g'; ++n) {
            key = call(KOS_SC_CONSOLE_READ, KOS_SC_STDIN, 0, 0);
            if (key < 0 && key != KOS_SC_E_AGAIN) return 6;
            if (key != 'g') (void)call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
        }
        if (key != 'g' || kos_user_dns_cancel(h) != KOS_SC_OK ||
            kos_user_dns_take(h, &r) != KOS_SC_E_HANDLE) return 7;
        const int32_t next = start("route.test");
        if (next <= h || !take(next, KOS_SC_OK, 0xc0000209u)) return 7;
        say("DNS FIRST PASS\n");
        return 0;
    }
    if (!strcmp(argv[1], "second")) {
        if (kos_user_dns_take(1, &r) != KOS_SC_E_HANDLE ||
            kos_user_dns_cancel(1) != KOS_SC_E_HANDLE ||
            r.status != 77 || r.ipv4 != 0x12345678u) return 8;
        const int32_t slow = start("slow.test"), missing = start("missing.test");
        if (slow <= 1 || missing <= 1 || missing == slow ||
            start("route.test") != KOS_SC_E_CAPACITY ||
            kos_user_dns_take(slow, &r) != KOS_SC_E_AGAIN ||
            kos_user_dns_cancel(slow) != KOS_SC_OK ||
            kos_user_dns_cancel(slow) != KOS_SC_E_HANDLE) return 9;
        say("DNS SECOND READY\n");
        if (!take(missing, KOS_SC_E_NOT_FOUND, 0)) return 10;
        say("DNS SECOND PASS\n");
        return 0;
    }
    return 11;
}
