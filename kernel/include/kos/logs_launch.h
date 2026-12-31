#ifndef KOS_LOGS_LAUNCH_H
#define KOS_LOGS_LAUNCH_H

/* argv[0] is launch metadata for the verified logs image, not a user option.
   Replacing it leaves all 15 possible user arguments intact. */
#define KOS_LOGS_PLAIN_ARGV0 "logs:plain"

static inline int kos_logs_arg_eq(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static inline int kos_logs_wants_view(int argc, const char* const* argv) {
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (kos_logs_arg_eq(a, "-l") || kos_logs_arg_eq(a, "-t") ||
            kos_logs_arg_eq(a, "-g") || kos_logs_arg_eq(a, "-b")) { ++i; continue; }
        if (kos_logs_arg_eq(a, "--text") || kos_logs_arg_eq(a, "--summary") ||
            kos_logs_arg_eq(a, "-s") || kos_logs_arg_eq(a, "-h") ||
            kos_logs_arg_eq(a, "--help")) return 0;
    }
    return 1;
}
/* The kernel supplies the foreground/capture decision, not the ELF. */
static inline int kos_logs_view_allowed(int argc, const char* const* argv,
                                        int foreground, int captured) {
    return foreground && !captured && kos_logs_wants_view(argc, argv);
}

static inline void kos_logs_plain_args(int argc, const char* const* argv, const char** out) {
    for (int i = 0; i < argc; ++i) out[i] = argv[i];
    out[0] = KOS_LOGS_PLAIN_ARGV0;
}
#endif
