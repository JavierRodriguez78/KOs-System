#include <kos/process_control.h>

#if KOS_PROCESS_CONTROL_OP == 1
#define CMD "kill"
#elif KOS_PROCESS_CONTROL_OP == 2
#define CMD "suspend"
#elif KOS_PROCESS_CONTROL_OP == 3
#define CMD "resume"
#else
#error Unknown process control operation
#endif

static volatile uint32_t revision = 1;
static int print(const char* text, int status) {
    unsigned n = 0;
    while (text[n]) ++n;
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT,(uint32_t)text,n) == (int32_t)n ? status : 2;
}
int main(int argc, char** argv) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3 || revision != 1) return 2;
    uint32_t pid = argc == 2 ? kos_control_parse_pid(argv[1]) : 0;
    if (!pid) return print("Usage: " CMD " <pid|id_hex>\n", 1);
    const int32_t rc = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_PROCESS_CONTROL),
                                         pid,KOS_PROCESS_CONTROL_OP,0);
    if (rc == KOS_SC_OK) return print(CMD ": request accepted\n", 0);
    if (rc == KOS_SC_E_AGAIN) return print(CMD ": incompatible process state\n", 3);
    if (rc == KOS_SC_E_NOT_FOUND || rc == KOS_SC_E_ACCESS)
        return print(CMD ": not found or permission denied\n", 4);
    return print(CMD ": control unavailable\n", 5);
}
