#include <kos/web_renderer.h>
#include "web_dom.h"
#include "web_css.h"
#include <lib/libc/string.h>

static struct web_dom dom;
static struct web_css css;
static volatile uint32_t private_state;

static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static int32_t send(kos_web_render_reply_t* r) {
    return call(KOS_SC_WEB_RENDER_REPLY,(uint32_t)(uintptr_t)r,sizeof(*r),0);
}
int main(int argc, char** argv) {
    if (argc != 5 || argv[2][1] || argv[3][1] ||
        argv[2][0] < '1' || argv[2][0] > '9' || argv[3][0] < '1' || argv[3][0] > '9') return 1;
    if (private_state) return 2;
    private_state = (uint32_t)argv[2][0];
    if (!strcmp(argv[1],"fault")) {
        /* Supervisor-only kernel virtual address, never exposed by the broker. */
        return (int)*(volatile uint32_t*)0x00100000u;
    }
    if (!strcmp(argv[1],"timeout")) {
        for (;;) (void)call(KOS_SC_SLEEP_TICKS,1,0,0);
    }
    if (strcmp(argv[1],"render")) return 3;
    /* Invoke actual syscall entry, including ones whose normal arguments are
     * malformed. Every denied operation must be rejected before dispatch. */
    static const uint32_t denied[] = {
        KOS_SC_FILE_OPEN,KOS_SC_FILE_READ,KOS_SC_FILE_WRITE,KOS_SC_FILE_LIST,
        KOS_SC_FILE_MKDIR,KOS_SC_BUILD_PUBLISH,KOS_SC_GFX_OPEN,KOS_SC_GFX_PRESENT,
        KOS_SC_AUDIO_OPEN,KOS_SC_G3D_OPEN,KOS_SC_CONSOLE_WRITE,KOS_SC_CONSOLE_READ,
        KOS_SC_TOP_PANEL,KOS_SC_PROC_CANCEL,KOS_SC_PROCESS_INFO,KOS_SC_PROCESS_LIST,
        KOS_SC_HARDWARE_INFO,KOS_SC_MEMORY_INFO,KOS_SC_PCI_ENTRY,KOS_SC_NET_INFO,
        KOS_SC_DNS_START,KOS_SC_TCP_CONNECT_IPV4,KOS_SC_TCP_LISTEN_IPV4,
        KOS_SC_PING_START,KOS_SC_ENTROPY,KOS_SC_TRUSTED_UTC,
        KOS_SC_EXEC_REQUEST,KOS_SC_PROCESS_CONTROL,KOS_SC_E1000_STATS,
        KOS_SC_CPU_SAMPLE,KOS_SC_CPU_RECORD,KOS_SC_CPU_LOAD_STEP,KOS_SC_CPU_ADMIN,KOS_SC_GPU_REPORT,KOS_SC_GPU_COMPUTE,KOS_SC_DISPLAY_INFO,KOS_SC_CURSOR_CONTROL,KOS_SC_MOUSE_INFO,KOS_SC_MOUSE_CALIBRATE,KOS_SC_AUDIO_DEVICE_INFO,KOS_SC_PIPE_CATALOG,KOS_SC_MQ_CATALOG,KOS_SC_MQ_SEND,KOS_SC_MQ_RECEIVE,KOS_SC_SELF_IDENTITY, KOS_SC_ACCOUNT_ADMIN, KOS_SC_WEB_IPC_OPEN,65535u
    };
    for (unsigned i=0;i<sizeof(denied)/sizeof(*denied);++i)
        if (call(denied[i],0,0,0)!=KOS_SC_E_ACCESS) return 4;
    kos_web_render_reply_t reply = {KOS_WEB_RENDER_VERSION,
        (uint32_t)(argv[2][0]-'0'),(uint32_t)(argv[3][0]-'0'),KOS_WEB_RENDER_INVALID,0,0,0};
    /* No malformed pointer, cross-document/origin or stale version accepted. */
    if (call(KOS_SC_WEB_RENDER_REPLY,0,sizeof(reply),0)!=KOS_SC_E_ADDRESS ||
        call(KOS_SC_WEB_RENDER_REPLY,(uint32_t)(uintptr_t)&reply,sizeof(reply)-1u,0)!=KOS_SC_E_ARGUMENT) return 5;
    ++reply.document;
    if (send(&reply)!=KOS_SC_E_ARGUMENT) return 6;
    --reply.document; ++reply.origin;
    if (send(&reply)!=KOS_SC_E_ARGUMENT) return 7;
    --reply.origin; ++reply.version;
    if (send(&reply)!=KOS_SC_E_ARGUMENT) return 8;
    --reply.version;
    if (web_dom_parse(argv[4],(uint32_t)strlen(argv[4]),&dom)==WEB_DOM_OK &&
        web_css_compute(&dom,(struct web_css_input){web_css_browser_defaults,web_css_browser_defaults_length},
                       (struct web_css_input){0,0},&css)==WEB_CSS_OK) {
        reply.status=KOS_WEB_RENDER_OK;
        reply.nodes=dom.count; reply.text_bytes=dom.used; reply.styled_nodes=css.count;
    }
    if (send(&reply)!=KOS_SC_OK || send(&reply)!=KOS_SC_E_EXISTS) return 9;
    return 0;
}
