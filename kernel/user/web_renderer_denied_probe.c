#include <kos/web_renderer.h>

int main(void) {
    kos_web_render_reply_t reply = {KOS_WEB_RENDER_VERSION,1,1,KOS_WEB_RENDER_OK,1,1,1};
    int32_t result = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_WEB_RENDER_REPLY),
                    (uint32_t)(uintptr_t)&reply,sizeof(reply),0);
    if (result != KOS_SC_E_ACCESS) return 1;
    static const char message[]="WEB UNGRANTED REPLY DENIED\n";
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CONSOLE_WRITE),
        KOS_SC_STDOUT,(uint32_t)(uintptr_t)message,sizeof(message)-1u) < 0;
}
