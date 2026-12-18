#include <kos/user_syscall.h>
#include <lib/libc/string.h>

static int say(const char* line) {
    const uint32_t length = strlen(line);
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT, (uint32_t)line, length) == (int32_t)length;
}

// Leave a full x87 register stack live while the scheduler sleeps this applet.
// No C floating-point operations run between these two assembly blocks.
static int check_round(uint32_t mode, uint32_t tag) {
    int32_t input[8], output[8], rounded;
    uint16_t original, actual;
    const uint16_t expected = (uint16_t)(0x037fu | (mode << 10));
    for (uint32_t i = 0; i < 8; ++i) input[i] = (int32_t)(tag + i * 17);
    __asm__ volatile ("fnstcw %0" : "=m"(original));
    __asm__ volatile ("fldcw %0\n\t"
                      "fildl 0(%1)\n\tfildl 4(%1)\n\tfildl 8(%1)\n\tfildl 12(%1)\n\t"
                      "fildl 16(%1)\n\tfildl 20(%1)\n\tfildl 24(%1)\n\tfildl 28(%1)"
                      : : "m"(expected), "r"(input) : "memory");

    int32_t slept = KOS_SC_E_AGAIN;
    for (uint32_t retry = 0; retry < 16 && slept == KOS_SC_E_AGAIN; ++retry) {
        slept = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_SLEEP_TICKS), 2, 0, 0);
        if (slept == KOS_SC_E_AGAIN)
            kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
    }

    const int32_t seven = 7, two = 2;
    __asm__ volatile ("fnstcw %[actual]\n\t"
                      "fistpl 28(%[out])\n\tfistpl 24(%[out])\n\tfistpl 20(%[out])\n\tfistpl 16(%[out])\n\t"
                      "fistpl 12(%[out])\n\tfistpl 8(%[out])\n\tfistpl 4(%[out])\n\tfistpl 0(%[out])\n\t"
                      "fildl %[seven]\n\tfidivl %[two]\n\tfistpl %[rounded]\n\t"
                      "fnclex"
                      : [actual] "=&m"(actual), [rounded] "=m"(rounded)
                      : [out] "r"(output), [seven] "m"(seven), [two] "m"(two)
                      : "memory");
    __asm__ volatile ("fldcw %0" : : "m"(original));
    if (slept != KOS_SC_OK) return 1;
    if (actual != expected) return 2;
    for (uint32_t i = 0; i < 8; ++i) if (output[i] != input[i]) return 3;
    return rounded != ((mode & 1u) ? 3 : 4) ? 4 : 0;
}

int kos_user_fputest(int argc, char** argv) {
    if (argc != 1) {
        const int help = argc == 2 && strcmp(argv[1], "--help") == 0;
        return say("Usage: fputest [--help]\nChecks x87 state across Ring 3 scheduling; no worker threads.\n") && help ? 0 : 1;
    }
    static const char* const failures[] = {
        "", "scheduler sleep", "control word", "register stack", "rounding"
    };
    for (uint32_t round = 0; round < 8; ++round) {
        const int error = check_round(round % 4, round * 137 + 1);
        if (error) {
            say("fputest: FAIL: ");
            say(failures[error]);
            say("\n");
            return 1;
        }
    }
    return say("fputest: OK (Ring 3, 8 sleeps, 4 x87 rounding modes)\n") ? 0 : 1;
}
