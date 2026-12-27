#include <kos/web_renderer.h>
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
int main(void) {
    kos_web_render_reply_t r = {KOS_WEB_RENDER_VERSION,1,2,KOS_WEB_RENDER_OK,2,12,2};
    CHECK(kos_web_render_reply_valid(&r,1,2));
    CHECK(!kos_web_render_reply_valid(&r,2,2));
    CHECK(!kos_web_render_reply_valid(&r,1,3));
    CHECK(!kos_web_render_reply_valid(&r,0,2));
    CHECK(!kos_web_render_reply_valid(&r,1,0));
    CHECK(!kos_web_render_reply_valid(0,1,2));
    r.version++; CHECK(!kos_web_render_reply_valid(&r,1,2)); r.version--;
    r.nodes=193; r.styled_nodes=193; CHECK(!kos_web_render_reply_valid(&r,1,2));
    r.nodes=2; r.styled_nodes=1; CHECK(!kos_web_render_reply_valid(&r,1,2));
    r.styled_nodes=2; r.text_bytes=8193; CHECK(!kos_web_render_reply_valid(&r,1,2));
    r.text_bytes=12; r.status=KOS_WEB_RENDER_INVALID; CHECK(!kos_web_render_reply_valid(&r,1,2));
    r.nodes=r.styled_nodes=r.text_bytes=0; CHECK(kos_web_render_reply_valid(&r,1,2));
    r.status=42; CHECK(!kos_web_render_reply_valid(&r,1,2));
    CHECK(KOS_SC_WEB_RENDER_REPLY != KOS_SC_EXEC_REQUEST);
    CHECK(!kos_web_renderer_allows(KOS_SC_EXEC_REQUEST));
    CHECK(!kos_web_renderer_allows(KOS_SC_CPU_LOAD_STEP));
    CHECK(!kos_web_renderer_allows(KOS_SC_CPU_ADMIN));
    CHECK(!kos_web_renderer_allows(KOS_SC_GPU_REPORT));
    CHECK(!kos_web_renderer_allows(KOS_SC_GPU_COMPUTE));
    CHECK(!kos_web_renderer_allows(KOS_SC_DISPLAY_INFO));
    CHECK(!kos_web_renderer_allows(KOS_SC_CURSOR_CONTROL));
    CHECK(!kos_web_renderer_allows(KOS_SC_MOUSE_INFO));
    CHECK(!kos_web_renderer_allows(KOS_SC_MOUSE_CALIBRATE));
    CHECK(!kos_web_renderer_allows(KOS_SC_AUDIO_DEVICE_INFO));
    CHECK(!kos_web_renderer_allows(KOS_SC_PIPE_CATALOG));
    CHECK(!kos_web_renderer_allows(KOS_SC_MQ_CATALOG));
    CHECK(!kos_web_renderer_allows(KOS_SC_MQ_SEND));
    CHECK(!kos_web_renderer_allows(KOS_SC_MQ_RECEIVE));

    CHECK(KOS_SC_ACCOUNT_ADMIN == 111 && !kos_web_renderer_allows(KOS_SC_ACCOUNT_ADMIN));
    CHECK(KOS_SC_SELF_IDENTITY == 110 && !kos_web_renderer_allows(KOS_SC_SELF_IDENTITY));
    for (uint32_t op=0; op<=65535; ++op) {
        const int allow=op==KOS_SC_GET_ABI_INFO||op==KOS_SC_YIELD||op==KOS_SC_EXIT||
            op==KOS_SC_SLEEP_TICKS||op==KOS_SC_UPTIME||op==KOS_SC_WEB_RENDER_REPLY||
            op==KOS_SC_WEB_IPC_SEND||op==KOS_SC_WEB_IPC_RECV||op==KOS_SC_WEB_IPC_FRAME;
        CHECK(kos_web_renderer_allows(op)==allow);
    }

    /* KOs Browser's renderer channel (#171, kos/web_render_ipc.h) */
    CHECK(!kos_web_renderer_allows(KOS_SC_WEB_IPC_OPEN));   /* only the browser asks for renderers */
    /* Keep published BIN ABI numbers stable, including the pending pipe catalog
       at 106. Browser IPC must live in its distinct 128–131 block. */
    CHECK(KOS_SC_CURSOR_CONTROL == 102 && KOS_SC_MOUSE_INFO == 103);
    CHECK(KOS_SC_MOUSE_CALIBRATE == 104 && KOS_SC_AUDIO_DEVICE_INFO == 105);
    CHECK(KOS_SC_WEB_IPC_OPEN == 128 && KOS_SC_WEB_IPC_SEND == 129);
    CHECK(KOS_SC_WEB_IPC_RECV == 130 && KOS_SC_WEB_IPC_FRAME == 131);
    CHECK(KOS_SC_PIPE_CATALOG == 106);
    CHECK(KOS_SC_MQ_CATALOG == 107);
    static unsigned char m[KOS_WEB_IPC_MESSAGE + 4];
    kos_web_ipc_header_t *h = (kos_web_ipc_header_t *)m;
    const uint32_t hs = sizeof *h;
    *h = (kos_web_ipc_header_t){KOS_WEB_IPC_VERSION, KOS_WEB_MSG_LOAD, 0, sizeof(kos_web_load_t)};
    CHECK(kos_web_ipc_valid(h, hs + h->length, 0));
    CHECK(!kos_web_ipc_valid(h, hs + h->length, 1));        /* a renderer cannot load documents */
    CHECK(!kos_web_ipc_valid(h, hs + h->length - 1, 0));    /* the length must match */
    CHECK(!kos_web_ipc_valid(0, hs, 0));
    CHECK(!kos_web_ipc_valid(h, hs - 1, 0));
    h->version++; CHECK(!kos_web_ipc_valid(h, hs + h->length, 0)); h->version--;
    h->type = KOS_WEB_MSG_DATA; h->length = KOS_WEB_IPC_PAYLOAD;
    CHECK(kos_web_ipc_valid(h, hs + h->length, 0));
    h->length = KOS_WEB_IPC_PAYLOAD + 1; CHECK(!kos_web_ipc_valid(h, hs + h->length, 0));
    h->length = 0; CHECK(!kos_web_ipc_valid(h, hs, 0));      /* no empty chunks */
    h->type = KOS_WEB_MSG_END; CHECK(kos_web_ipc_valid(h, hs, 0)); CHECK(!kos_web_ipc_valid(h, hs, 1));
    h->type = KOS_WEB_MSG_VIEW; h->length = sizeof(kos_web_view_t); CHECK(kos_web_ipc_valid(h, hs + h->length, 0));
    h->type = KOS_WEB_MSG_INPUT; h->length = sizeof(kos_web_input_t); CHECK(kos_web_ipc_valid(h, hs + h->length, 0));
    h->type = KOS_WEB_MSG_STATE; h->length = sizeof(kos_web_state_t);
    CHECK(kos_web_ipc_valid(h, hs + h->length, 1));
    CHECK(!kos_web_ipc_valid(h, hs + h->length, 0));        /* nor can a browser forge a state */
    h->type = KOS_WEB_MSG_NAVIGATE; h->length = 1; CHECK(kos_web_ipc_valid(h, hs + 1, 1));
    h->length = 0; CHECK(!kos_web_ipc_valid(h, hs, 1));
    h->length = KOS_WEB_URL_MAX; CHECK(!kos_web_ipc_valid(h, hs + h->length, 1));
    /* The page's requests (#172): asked by the renderer, answered by the browser */
    h->type = KOS_WEB_MSG_FETCH; h->length = sizeof(kos_web_fetch_t);
    CHECK(kos_web_ipc_valid(h, hs + h->length, 1) && !kos_web_ipc_valid(h, hs + h->length, 0));
    h->length = sizeof(kos_web_fetch_t) - 1; CHECK(!kos_web_ipc_valid(h, hs + h->length, 1));
    h->type = KOS_WEB_MSG_CANCEL; h->length = 4;
    CHECK(kos_web_ipc_valid(h, hs + 4, 1) && !kos_web_ipc_valid(h, hs + 4, 0));
    h->length = 8; CHECK(!kos_web_ipc_valid(h, hs + 8, 1));
    h->type = KOS_WEB_MSG_REPLY; h->length = sizeof(kos_web_reply_t);
    CHECK(kos_web_ipc_valid(h, hs + h->length, 0) && !kos_web_ipc_valid(h, hs + h->length, 1));
    h->type = KOS_WEB_MSG_BODY; h->length = 5;
    CHECK(kos_web_ipc_valid(h, hs + 5, 0) && !kos_web_ipc_valid(h, hs + 5, 1));
    h->length = 4; CHECK(!kos_web_ipc_valid(h, hs + 4, 0));   /* an id and no bytes */
    h->length = KOS_WEB_IPC_PAYLOAD; CHECK(kos_web_ipc_valid(h, hs + h->length, 0));
    for (uint32_t t = 0; t < 64; ++t) {                      /* unknown types, both ways */
        if (t == KOS_WEB_MSG_LOAD || t == KOS_WEB_MSG_DATA || t == KOS_WEB_MSG_END ||
            t == KOS_WEB_MSG_VIEW || t == KOS_WEB_MSG_INPUT || t == KOS_WEB_MSG_STATE || t == KOS_WEB_MSG_NAVIGATE ||
            t == KOS_WEB_MSG_FETCH || t == KOS_WEB_MSG_CANCEL || t == KOS_WEB_MSG_REPLY || t == KOS_WEB_MSG_BODY) continue;
        h->type = t; h->length = 4;
        CHECK(!kos_web_ipc_valid(h, hs + 4, 0) && !kos_web_ipc_valid(h, hs + 4, 1));
    }
    CHECK(kos_web_frame_size_valid(1, 1) && kos_web_frame_size_valid(KOS_WEB_FRAME_MAX_W, KOS_WEB_FRAME_MAX_H));
    CHECK(!kos_web_frame_size_valid(0, 1) && !kos_web_frame_size_valid(1, 0));
    CHECK(!kos_web_frame_size_valid(KOS_WEB_FRAME_MAX_W + 1, 1) && !kos_web_frame_size_valid(1, KOS_WEB_FRAME_MAX_H + 1));
    CHECK(sizeof(kos_web_load_t) <= KOS_WEB_IPC_PAYLOAD && KOS_WEB_URL_MAX > 1200u);
    CHECK(sizeof(kos_web_reply_t) <= KOS_WEB_IPC_PAYLOAD && sizeof(kos_web_fetch_t) <= KOS_WEB_IPC_PAYLOAD);
    return 0;
}
