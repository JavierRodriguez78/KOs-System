// rm FILE...: removes files, never directories (#389). Writable only below
// /home and /tmp.
#include "../../../../user/gfx_demo_runtime.h"
#include "../../../../user/file_diagnostic.h"

int main(void) {
    const int argc = kos_argc();
    if (argc < 2) { emit("Usage: rm FILE...\n"); return 1; }
    int status = 0;
    for (int i = 1; i < argc; ++i) {
        const int32_t r = call(KOS_SC_FILE_REMOVE, (uintptr_t)kos_argv(i), 0, 0);
        if (r < 0) status = file_problem("rm", kos_argv(i), r);
    }
    return status;
}
