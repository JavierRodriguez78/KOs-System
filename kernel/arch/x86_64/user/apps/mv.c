// mv FROM TO: renames or moves a file or directory; never replaces one
// (#389). Both below /home or /tmp.
#include "../../../../user/gfx_demo_runtime.h"
#include "../../../../user/file_diagnostic.h"

int main(void) {
    if (kos_argc() != 3) { emit("Usage: mv FROM TO\n"); return 1; }
    const int32_t r = call(KOS_SC_FILE_RENAME, (uintptr_t)kos_argv(1), (uintptr_t)kos_argv(2), 0);
    return r < 0 ? file_problem("mv", kos_argv(1), r) : 0;
}
