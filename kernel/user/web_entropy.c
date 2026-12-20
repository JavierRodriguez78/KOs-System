#include "web_entropy.h"
#include <kos/user_syscall.h>

int kos_web_drbg_entropy(void* context, unsigned char* output, size_t length) {
    (void)context;
    if (!output || !length || length > KOS_SC_ENTROPY_MAX) return KOS_SC_E_ARGUMENT;
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_ENTROPY),
                     (uint32_t)(uintptr_t)output, (uint32_t)length, 0);
}

const char* kos_web_entropy_error(int error) {
    if (error == KOS_SC_OK) return 0;
    if (error == KOS_SC_E_AGAIN) return "TLS blocked: entropy temporarily unavailable";
    return "TLS blocked: no trusted entropy";
}
