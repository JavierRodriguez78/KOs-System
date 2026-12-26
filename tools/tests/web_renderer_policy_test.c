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
    for (uint32_t op=0; op<=65535; ++op) {
        const int allow=op==KOS_SC_GET_ABI_INFO||op==KOS_SC_YIELD||op==KOS_SC_EXIT||
            op==KOS_SC_SLEEP_TICKS||op==KOS_SC_UPTIME||op==KOS_SC_WEB_RENDER_REPLY;
        CHECK(kos_web_renderer_allows(op)==allow);
    }
    return 0;
}
