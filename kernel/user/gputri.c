#include "gfx_demo_runtime.h"
#include <kos/user_media.h>
#include <kos/gputri_command.h>

#define W 240u
#define H 180u
#define P KOS_FX_ONE
static uint32_t color[W*H];
static kos_g3d_context_t ctx;
static const kos_g3d_vertex_t triangle[3] = {
    {0,KOS_FX(0.72),KOS_FX(0.25),0,0,0x36C8F2},
    {-KOS_FX(0.66),-KOS_FX(0.60),KOS_FX(0.25),0,0,0x36C8F2},
    {KOS_FX(0.66),-KOS_FX(0.60),KOS_FX(0.25),0,0,0x36C8F2}
};
static int32_t frame(kos_gfx_window_t win,int32_t turn,int visible) {
    int32_t r=kos_g3d_clear(&ctx,KOS_G3D_CLEAR_COLOR,0x172438);
    if(r!=KOS_GFX_OK)return r;
    if(visible) {
        kos_g3d_mat4_t mat;
        kos_g3d_mat4_rotate_z(&mat,turn);
        kos_g3d_set_model(&ctx,&mat);
        r=kos_g3d_draw_triangles(&ctx,triangle,3);
        if(r!=KOS_GFX_OK)return r;
    }
    return kos_g3d_present(&ctx,win);
}
int main(void) {
    uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));if((cs&3)!=3)return 2;
    int argc=kos_argc();
    const char* argv[6];
    kos_gputri_args_t args;
    if(argc>6||argc<1)return kos_printf("Usage: gputri [--software|--hardware] [--seconds 1..60]\n"),1;
    for(int i=0;i<argc;++i)argv[i]=kos_argv(i);
    if(!kos_gputri_parse(argc,argv,&args)){
        kos_printf("Usage: gputri [--software|--hardware] [--seconds 1..60]\n");return 1;
    }
    int32_t features=kos_user_media_features();
    if(features<0||!(features&KOS_USER_MEDIA_GFX)){
        kos_printf("gputri: needs the graphical desktop\n");return 1;
    }
    const kos_g3d_target_t target={color,W,H,W*4};
    const kos_g3d_options_t opts={sizeof(opts),args.mode,KOS_G3D_FLAG_DEVICE_PIXELS};
    kos_g3d_backend_info_t info={0};
    info.struct_size=sizeof(info);
    int32_t r=kos_g3d_init_ex(&ctx,&target,0,0,&opts,&info);
    if(r!=KOS_GFX_OK){
        kos_printf("gputri: no renderer (%s)\n",kos_g3d_reason_text(info.reason));return 2;
    }
    const int device=info.backend==KOS_G3D_BACKEND_DEVICE;
    kos_printf("gputri: renderer %s (%s); frames=%u\n",
        device?"virtual 3D device":"CPU",kos_g3d_reason_text(info.reason),info.frames);
    kos_g3d_set_cull(&ctx,KOS_G3D_CULL_NONE);
    kos_gfx_window_desc_t desc={0};
    desc.struct_size=sizeof(desc);desc.abi_version=KOS_GFX_ABI_VERSION;
    desc.width=W;desc.height=H;desc.format=KOS_GFX_FORMAT_XRGB8888;
    snprintf(desc.title,sizeof(desc.title),"gputri %s",device?"virtual GPU":"CPU");
    kos_gfx_window_t win;
    if(kos_gfx_open(&desc,&win)!=KOS_GFX_OK){
        kos_g3d_destroy(&ctx);kos_printf("gputri: window unavailable\n");return 2;
    }
    kos_printf("gputri: window=%u; Space toggles triangle, Esc or close quits\n",win);
    unsigned frames=0;int visible=1,quit=0,failed=0;
    const uint32_t start=kos_uptime_ms();
    while(!quit) {
        kos_gfx_event_t ev;
        while((r=kos_gfx_next_event(win,&ev,0))>0) {
            if(ev.type==KOS_GFX_EVENT_CLOSE||(ev.type==KOS_GFX_EVENT_KEY_DOWN&&ev.key==KOS_GFX_KEY_ESCAPE)){quit=1;break;}
            if(ev.type==KOS_GFX_EVENT_KEY_DOWN&&ev.key==KOS_GFX_KEY_SPACE&&!(ev.flags&KOS_GFX_EVF_REPEAT))visible=!visible;
        }
        if(quit)break;
        if(r<0){failed=1;break;}
        uint32_t elapsed=(kos_uptime_ms()-start)&0x7fffffffu;
        if(args.seconds&&elapsed>=args.seconds*1000u)break;
        int32_t turn=(int32_t)(((elapsed%4000u)*65536u)/4000u);
        r=frame(win,turn,visible);
        if(r==KOS_GFX_E_DEVICE_LOST){
            kos_g3d_backend_info(&ctx,&info);
            if(info.backend==KOS_G3D_BACKEND_CPU&&args.mode==KOS_G3D_MODE_AUTO){
                kos_printf("gputri: device lost, CPU fallback\n");
                r=frame(win,turn,visible);
            }
        }
        if(r!=KOS_GFX_OK){failed=1;break;}
        ++frames;
        if(kos_user_media_call(KOS_SC_SLEEP_TICKS,3,0,0)!=KOS_SC_OK){failed=1;break;}
    }
    kos_g3d_destroy(&ctx);kos_gfx_close(win);
    kos_printf("gputri: %s frames=%u (Ring 3)\n",failed?"stopped with error":"closed cleanly",frames);
    return failed?2:0;
}
