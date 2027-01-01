// mkdir [-p] DIR...: new directories (#389); -p makes the missing parents
// and accepts one that exists. Writable only below /home and /tmp.
#include "../../../../user/gfx_demo_runtime.h"
#include "../../../../user/file_diagnostic.h"

int main(void) {
    const int argc = kos_argc();
    int i = 1, parents = 0;
    if (i < argc && eq(kos_argv(i), "-p")) { parents = 1; ++i; }
    if (i >= argc) { emit("Usage: mkdir [-p] DIR...\n"); return 1; }
    int status = 0;
    for (; i < argc; ++i) {
        const int32_t r = call(KOS_SC_FILE_MKDIR, (uintptr_t)kos_argv(i), parents ? KOS_SC_MKDIR_PARENTS : 0, 0);
        if (r < 0) status = file_problem("mkdir", kos_argv(i), r);
    }
    return status;
}
