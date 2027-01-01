// cat FILE...: the files' bytes to the terminal (#389). Portable Ring 3
// source: the file syscalls of kos/user_syscall.h, pointer-sized arguments.
#include "../../../../user/gfx_demo_runtime.h"
#include "../../../../user/file_diagnostic.h"

int main(void) {
    const int argc = kos_argc();
    if (argc < 2) { emit("Usage: cat FILE...\n"); return 1; }
    int status = 0;
    for (int i = 1; i < argc; ++i) {
        const char* path = kos_argv(i);
        const int32_t h = call(KOS_SC_FILE_OPEN, (uintptr_t)path, KOS_SC_OPEN_READ, 0);
        if (h < 0) { status = file_problem("cat", path, h); continue; }
        char buf[KOS_SC_IO_BYTES + 1];
        int32_t n;
        while ((n = call(KOS_SC_FILE_READ, (uintptr_t)h, (uintptr_t)buf, KOS_SC_IO_BYTES)) > 0) {
            for (int32_t k = 0; k < n; ++k)
                if (buf[k] == 0) buf[k] = '.';
            buf[n] = 0;
            if (!emit(buf)) { n = KOS_SC_E_IO; break; }
        }
        call(KOS_SC_FILE_CLOSE, (uintptr_t)h, 0, 0);
        if (n < 0) status = file_problem("cat", path, n);
    }
    return status;
}
