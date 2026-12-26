#include <kos/web_renderer.h>

int main(void) {
    kos_web_render_reply_t reply = {KOS_WEB_RENDER_VERSION,1,1,KOS_WEB_RENDER_OK,1,1,1};
    int32_t result = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_WEB_RENDER_REPLY),
                    (uint32_t)(uintptr_t)&reply,sizeof(reply),0);
    if (result != KOS_SC_E_ACCESS) return 1;
    /* The browser channel is also unavailable to an ordinary user program,
       including root: a valid opcode alone must not grant the renderer role. */
    static const uint32_t ops[] = {
        KOS_SC_WEB_IPC_OPEN, KOS_SC_WEB_IPC_SEND,
        KOS_SC_WEB_IPC_RECV, KOS_SC_WEB_IPC_FRAME
    };
    for (unsigned i = 0; i < sizeof(ops) / sizeof(*ops); ++i)
        if (kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, ops[i]),
                              0, 0, 0) != KOS_SC_E_ACCESS) return 2;
    static const char message[]="WEB UNGRANTED REPLY DENIED\n";
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CONSOLE_WRITE),
        KOS_SC_STDOUT,(uint32_t)(uintptr_t)message,sizeof(message)-1u) < 0;
}
