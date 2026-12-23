#include <kos/kcurses.h>
#include <lib/libc/keys.h>

static volatile uint32_t demo_revision = 1;

static int print(const char* line) {
    uint32_t n = 0;
    while (line[n]) ++n;
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT, (uint32_t)line, n) == (int32_t)n;
}
static int eq(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

/* Per-process cells. The trusted foreground shell restores its own console. */
static kos_kcurses_t console_surface;

static int kcurses_demo(void) {
    kos_top_panel_info_t panel;
    if (kcurses_query(&panel) != KOS_SC_OK)
        return print("kcurses: requires a foreground Ring 3 terminal.\n") ? 1 : 2;
    kcurses_begin(&console_surface, panel.cols, panel.rows, 0x07);
    kcurses_fill(&console_surface, 0, 0x2f);
    kcurses_text(&console_surface, 1, 0, "KOs kcurses | Ring 3", 0x2f);
    kcurses_text(&console_surface, 1, 2, "Pulsa Q o Intro.", 0x07);
    kcurses_text(&console_surface, 1, 3, "Solo controla esta consola.", 0x07);
    if (kcurses_present(&console_surface) != KOS_SC_OK) return 1;
    for (;;) {
        const int32_t k = kcurses_key();
        if (k == 'q' || k == 'Q' || k == '\n' || k == (uint8_t)KOS_KEY_F10)
            return print("kcursers: fin\n") ? 0 : 1;
        if (k < 0 && k != KOS_SC_E_AGAIN) return 1;
        int32_t slept = KOS_SC_E_AGAIN;
        for (unsigned attempt = 0; attempt < 120000 && slept == KOS_SC_E_AGAIN; ++attempt) {
            slept = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_SLEEP_TICKS), 1, 0, 0);
            if (slept == KOS_SC_E_AGAIN)
                kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
        }
        if (slept != KOS_SC_OK) return 1;
    }
}

int main(int argc, char** argv) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3 || demo_revision != 1) return 1;
    if (argc == 1) return kcurses_demo();
    if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help")))
        return print("Usage: kcurses (Ring 3 console demo)\n") ? 0 : 1;
    print("Usage: kcurses [--help]\n");
    return 1;
}
