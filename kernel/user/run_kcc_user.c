#include <kos/user_syscall.h>

static volatile uint32_t revision = 1;
static int print(const char* line) {
    uint32_t n = 0;
    while (line[n]) ++n;
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT, (uint32_t)line, n) == (int32_t)n;
}
int main(int argc, char** argv) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3 || revision != 1) return 1;
    if (argc < 2 || argc - 1 > KOS_SC_EXEC_MAX_ARGS)
        return print("Usage: run-kcc-user <archivo.uelf> [args]\n") ? 1 : 2;
    kos_user_exec_request_t req = {0};
    req.argc = (uint32_t)argc - 1;
    for (int i = 1; i < argc; ++i) {
        uint32_t n = 0;
        do {
            if (req.bytes >= KOS_SC_EXEC_ARGS || n >= KOS_SC_EXEC_ARG_BYTES)
                return print("run-kcc-user: arguments too long\n") ? 1 : 2;
            req.argv[req.bytes++] = argv[i][n];
        } while (argv[i][n++]);
    }
    const int32_t result = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_EXEC_REQUEST),
                                             (uint32_t)&req, sizeof(req), 0);
    if (result != KOS_SC_OK) return print("run-kcc-user: execution request denied\n") ? 1 : 2;
    return 0;
}
