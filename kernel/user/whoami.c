#include "gfx_demo_runtime.h"
#include <kos/user_syscall.h>
#include <kos/user_media.h>

int main(void) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs,%0" : "=r"(cs));
    if ((cs & 3) != 3) return 2;
    if (kos_argc() != 1) { kos_puts("Usage: whoami\n"); return 1; }
    kos_user_identity_t identity = {0};
    if (kos_user_media_call(KOS_SC_SELF_IDENTITY,(uint32_t)(uintptr_t)&identity,
                            sizeof(identity),0) != KOS_SC_OK ||
        identity.size != sizeof(identity) || !identity.name[0] ||
        identity.name[sizeof(identity.name)-1]) {
        kos_puts("whoami: identity unavailable\n"); return 1;
    }
    kos_puts(identity.name);
    kos_puts("\n");
    return 0;
}
