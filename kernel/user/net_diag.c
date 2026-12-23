#include "net_diag_format.h"
static kos_e1000_stats_t info;
static int emit(const char* line, unsigned n) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT,(uint32_t)line,n) == (int32_t)n;
}
int main(int argc, char** argv) {
    (void)argv;
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3) return 2;
    if (argc != 1)
        return net_diag_text(emit,KOS_RXSNAP_COMMAND ? "usage: rxsnap\n" : "usage: netstats\n") ? 1 : 2;
    if (kos_user_e1000_stats(&info) != KOS_SC_OK || !net_diag_valid(&info))
        return net_diag_text(emit,"e1000: software snapshot unavailable\n") ? 1 : 2;
    return net_diag_render(&info,KOS_RXSNAP_COMMAND,emit) ? 0 : 2;
}
