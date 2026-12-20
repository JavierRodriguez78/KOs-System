#include "web_runtime.h"
#include "web_css_corpus.h"

int main(void) {
    const int failure = css_corpus();
    if (failure) return failure;
    static const char pass[] = "WEB CSS PASS\n";
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
        KOS_SC_STDOUT, (uint32_t)(uintptr_t)pass, sizeof(pass)-1) < 0;
}
