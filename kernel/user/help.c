#include <kos/kcurses.h>
#include <lib/libc/keys.h>
#include <kos/help_status.h>

static volatile uint32_t help_revision = 1;
static kos_kcurses_t console_surface;
static int eq(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    for (unsigned attempt = 0; attempt < 120000; ++attempt) {
        const int32_t status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
        if (status != KOS_SC_E_AGAIN) return status;
        kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
    }
    return KOS_SC_E_AGAIN;
}
static int emit(const char* text) {
    while (*text) {
        uint32_t n = 0;
        while (n < KOS_SC_MAX_WRITE && text[n]) ++n;
        if (call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)text, n) != (int32_t)n) return 0;
        text += n;
    }
    return 1;
}
#include "help_browser.inc"

int main(int argc, char** argv) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3 || help_revision != 1) return 1;
    // The launcher adds its own bounded snapshot after the user's arguments.
    if (argc < 2 || !help_set_snapshot(argv[argc - 1]))
        return emit("help: catalog state unavailable\n") ? 1 : 2;
    return help_command(argc - 1, argv);
}
