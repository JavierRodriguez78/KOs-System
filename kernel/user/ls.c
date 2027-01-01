#include "gfx_demo_runtime.h"
#include "file_diagnostic.h"

static int list_directory(int argc, const char* const* argv) {
    static const char usage[] = "Usage: ls [-l] [-a] [--] [directory]\n";
    int i = 1, all = 0, detailed = 0;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        if (eq(argv[i], "-h") || eq(argv[i], "--help")) return emit(usage) ? 0 : 1;
        if (eq(argv[i], "--")) { ++i; break; }
        const char* opt = argv[i] + 1;
        if (!*opt) { emit(usage); return 1; }
        for (; *opt; ++opt) {
            if (*opt == 'a') all = 1;
            else if (*opt == 'l') detailed = 1;
            else { emit(usage); return 1; }
        }
    }
    if (argc - i > 1) { emit(usage); return 1; }
    const char* path = i < argc ? argv[i] : ".";
    const int32_t h = call(KOS_SC_FILE_OPEN, (uintptr_t)path, KOS_SC_OPEN_DIRECTORY, 0);
    if (h < 0) return file_problem("ls", path, h);
    kos_user_dirent_t e;
    int32_t n;
    while ((n = call(KOS_SC_FILE_LIST, (uintptr_t)h, (uintptr_t)&e, sizeof(e))) > 0) {
        if (!all && ((e.flags & KOS_SC_DIRENT_HIDDEN) || e.name[0] == '.')) continue;
        const int directory = (e.flags & KOS_SC_DIRENT_DIR) != 0;
        if ((detailed && (!emit(directory ? "dir  " : "file ") ||
                           !emit_size(e.size) || !emit(" "))) ||
            !emit(e.name) || !emit(directory ? "/\n" : "\n")) {
            n = KOS_SC_E_CAPACITY;
            break;
        }
    }
    const int32_t closed = call(KOS_SC_FILE_CLOSE, h, 0, 0);
    return n < 0 || closed < 0 ? file_problem("ls", path, n < 0 ? n : closed) : 0;
}

int main(void) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs,%0" : "=r"(cs));
    if ((cs & 3) != 3) return 2;
    const int argc = kos_argc();
    const char* argv[16];
    if (argc < 1 || argc > 16) return 1;
    for (int i = 0; i < argc; ++i) {
        argv[i] = kos_argv(i);
        if (!argv[i]) return 1;
    }
    return list_directory(argc, argv);
}
