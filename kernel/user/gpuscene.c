#include "gfx_demo_runtime.h"
#include <kos/user_media.h>
#include <kos/gputri_command.h>
#include <kos/gfx_scene_reference.h>

// Two views in one 320x120 surface. The CPU reference is a private 160x120
// image in a power-of-two texture buffer. The other half is rendered by the
// selected backend; the CPU reference is composited as an ordinary texture.
// No readback of device-owned pixels or privileged operations.
#define PANEL_W 160u
#define H 120u
#define W (PANEL_W*2u)
#define TW 256u
#define TH 128u
static uint32_t reference[TW*TH], reference_depth[PANEL_W*H];
static uint32_t screen[W*H], screen_depth[W*H];
static kos_g3d_context_t cpu, primary;
static kos_scene_calls_t scene;
static kos_g3d_mat4_t left_clip;
static const kos_g3d_texture_t ref_tex={reference,TW,TH,TW*4};
#define U KOS_FX_RATIO(PANEL_W,TW)
#define V KOS_FX_RATIO(H,TH)
#define F KOS_FX_ONE
static const kos_g3d_vertex_t right_quad[6]={
    {0,F,0,0,0,0},{0,-F,0,0,V,0},{F,-F,0,U,V,0},
    {0,F,0,0,0,0},{F,-F,0,U,V,0},{F,F,0,U,0,0}
};

static int32_t composite(void) {
    kos_g3d_mat4_t id;kos_g3d_mat4_identity(&id);
    int32_t r;
    if((r=kos_g3d_set_model(&primary,&id))!=KOS_GFX_OK||
       (r=kos_g3d_set_cull(&primary,KOS_G3D_CULL_NONE))!=KOS_GFX_OK||
       (r=kos_g3d_set_texture(&primary,&ref_tex))!=KOS_GFX_OK||
       (r=kos_g3d_set_texture_mode(&primary,KOS_G3D_TEXTURE_REPLACE))!=KOS_GFX_OK)return r;
    return kos_g3d_draw_triangles(&primary,right_quad,6);
}
static uint32_t hash_ref(uint32_t* drawn) {
    uint32_t h=2166136261u;*drawn=0;
    for(uint32_t y=0;y<H;++y)for(uint32_t x=0;x<PANEL_W;++x) {
        uint32_t p=reference[y*TW+x]&0xffffffu;
        h=(h^p)*16777619u;if(p!=KOS_SCENE_BACKGROUND)++*drawn;
    }
    return h;
}
static int near(uint32_t a,uint32_t b) {
    for(unsigned shift=0;shift<24;shift+=8) {
        int32_t d=(int32_t)((a>>shift)&255)-(int32_t)((b>>shift)&255);
        if(d>3||d< -3)return 0;
    }
    return 1;
}
static uint32_t compare_left(void) {
    unsigned wrong=0;
    for(unsigned y=0;y<H;++y)for(unsigned x=0;x<PANEL_W;++x) {
        uint32_t got=screen[y*W+x],want=reference[y*TW+x];
        if(near(got,want))continue;
        int matched=0;
        for(unsigned ny=y?y-1:0;ny<H&&ny<=y+1;++ny)
            for(unsigned nx=x?x-1:0;nx<PANEL_W&&nx<=x+1;++nx)
                if(near(got,reference[ny*TW+nx]))matched=1;
        if(!matched)++wrong;
    }
    return wrong;
}
static unsigned compare_right(void) {
    unsigned wrong=0;
    for(unsigned y=0;y<H;++y)for(unsigned x=0;x<PANEL_W;++x)
        if(!near(screen[y*W+PANEL_W+x],reference[y*TW+x]))++wrong;
    return wrong;
}
static const char* backend_name(const kos_g3d_backend_info_t* i) {
    return i->backend==KOS_G3D_BACKEND_DEVICE?"virtual GPU":"CPU";
}
struct Metrics {uint32_t n,cpu,scene,compose,present;};
static void metrics(struct Metrics* m,const kos_g3d_backend_info_t* info) {
    if(!m->n)return;
    kos_printf("gpuscene: samples=%u backend=%s CPU_draw_us=%u scene_draw_us=%u compose_us=%u present_us=%u\n",
       m->n,backend_name(info),m->cpu/m->n,m->scene/m->n,m->compose/m->n,m->present/m->n);
    *m=(struct Metrics){0};
}

int main(void) {
    uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));if((cs&3)!=3)return 2;
    int argc=kos_argc();
    const char* argv[6];
    kos_gputri_args_t args;
    if(argc>6||argc<1){kos_printf("Usage: gpuscene [--software|--hardware] [--seconds 1..60]\n");return 1;}
    for(int i=0;i<argc;++i)argv[i]=kos_argv(i);
    if(!kos_gputri_parse(argc,argv,&args)){kos_printf("Usage: gpuscene [--software|--hardware] [--seconds 1..60]\n");return 1;}
    int32_t features=kos_user_media_features();
    if(features<0||!(features&KOS_USER_MEDIA_GFX)){kos_printf("gpuscene: needs the graphical desktop\n");return 1;}
    const kos_g3d_target_t cpu_target={reference,PANEL_W,H,TW*4};
    const kos_g3d_target_t target={screen,W,H,W*4};
    const kos_g3d_options_t software={sizeof(software),KOS_G3D_MODE_SOFTWARE,0};
    kos_g3d_options_t opts={sizeof(opts),args.mode,KOS_G3D_FLAG_DEVICE_PIXELS};
    kos_g3d_backend_info_t info={0};info.struct_size=sizeof(info);
    int32_t r=kos_g3d_init_ex(&cpu,&cpu_target,reference_depth,sizeof(reference_depth),&software,0);
    if(r!=KOS_GFX_OK){kos_printf("gpuscene: CPU reference unavailable\n");return 2;}
    r=kos_g3d_init_ex(&primary,&target,screen_depth,sizeof(screen_depth),&opts,&info);
    if(r==KOS_GFX_OK&&info.backend==KOS_G3D_BACKEND_DEVICE&&!(info.device_caps&KOS_G3D_CAP_MODULATE)){
        kos_g3d_destroy(&primary);
        if(args.mode==KOS_G3D_MODE_HARDWARE){r=KOS_GFX_E_UNAVAILABLE;info.backend=KOS_G3D_BACKEND_NONE;info.reason=KOS_G3D_REASON_MISSING_CAPS;}
        else {opts.mode=KOS_G3D_MODE_SOFTWARE;r=kos_g3d_init_ex(&primary,&target,screen_depth,sizeof(screen_depth),&opts,&info);}
        kos_printf("gpuscene: missing required texture modulation on device\n");
    }
    if(r!=KOS_GFX_OK){kos_printf("gpuscene: no renderer (%s)\n",kos_g3d_reason_text(info.reason));kos_g3d_destroy(&cpu);return 2;}
    kos_g3d_mat4_identity(&left_clip);left_clip.m[0]=KOS_FX_HALF;left_clip.m[3]=-KOS_FX_HALF;
    kos_gfx_window_desc_t desc={0};desc.struct_size=sizeof(desc);desc.abi_version=KOS_GFX_ABI_VERSION;
    desc.width=W;desc.height=H;desc.format=KOS_GFX_FORMAT_XRGB8888;
    snprintf(desc.title,sizeof(desc.title),"gpuscene %s | CPU",backend_name(&info));
    kos_gfx_window_t win=0;
    if(kos_gfx_open(&desc,&win)!=KOS_GFX_OK){kos_g3d_destroy(&primary);kos_g3d_destroy(&cpu);kos_printf("gpuscene: window unavailable\n");return 2;}
    kos_printf("gpuscene: left=%s right=CPU (%s); frames=%u\n",backend_name(&info),kos_g3d_reason_text(info.reason),info.frames);
    kos_printf("gpuscene: window=%u; Space pauses, Esc closes\n",win);
    if(info.backend==KOS_G3D_BACKEND_DEVICE)
        kos_printf("gpuscene: device-owned pixels; visual comparison, no GPU readback claim\n");
    const uint32_t start=kos_uptime_ms();
    uint32_t last=start,rotation=0,frames=0;
    struct Metrics m={0};
    int paused=0,quit=0,failed=0,redraw=1;
    while(!quit) {
        kos_gfx_event_t ev;
        while((r=kos_gfx_next_event(win,&ev,0))>0) {
            if(ev.type==KOS_GFX_EVENT_CLOSE||(ev.type==KOS_GFX_EVENT_KEY_DOWN&&ev.key==KOS_GFX_KEY_ESCAPE)){quit=1;break;}
            if(ev.type==KOS_GFX_EVENT_KEY_DOWN&&ev.key==KOS_GFX_KEY_SPACE&&!(ev.flags&KOS_GFX_EVF_REPEAT)) {
                paused=!paused;redraw=1;kos_printf("gpuscene: %s\n",paused?"paused":"resumed");
            }
        }
        if(quit)break;
        if(r<0){failed=1;break;}
        uint32_t now=kos_uptime_ms(),dt=(now-last)&0x7fffffffu;last=now;
        if(args.seconds&&((now-start)&0x7fffffffu)>=args.seconds*1000u)break;
        if(!paused){if(frames)rotation=(rotation+(dt>200?200:dt))%24000u;redraw=1;}
        if(redraw) {
            int32_t angle=KOS_SCENE_BOOT_ANGLE+(int32_t)(rotation*65536u/12000u);
            kos_scene_prepare(&scene,angle);
            uint32_t t0=kos_uptime_us();
            r=kos_scene_render(&cpu,&scene,0);
            uint32_t t1=kos_uptime_us();
            if(r!=KOS_GFX_OK){failed=1;break;}
            int retry=0;
            uint32_t td=0,tc=0,tp=0;
            do {
                uint32_t a=kos_uptime_us();
                r=kos_scene_render(&primary,&scene,&left_clip);
                uint32_t b=kos_uptime_us();
                if(r==KOS_GFX_OK)r=composite();
                uint32_t c=kos_uptime_us();
                if(r==KOS_GFX_OK)r=kos_g3d_present(&primary,win);
                uint32_t d=kos_uptime_us();
                td=b-a;tc=c-b;tp=d-c;
                if(r!=KOS_GFX_E_DEVICE_LOST||retry)break;
                kos_g3d_backend_info_t previous=info;
                kos_g3d_backend_info(&primary,&info);
                if(info.backend!=KOS_G3D_BACKEND_CPU||args.mode==KOS_G3D_MODE_HARDWARE)break;
                metrics(&m,&previous);
                kos_printf("gpuscene: virtual device lost, CPU fallback\n");
                // Do not leave a window labelled as GPU after fallback.
                kos_gfx_close(win);win=0;
                snprintf(desc.title,sizeof(desc.title),"gpuscene CPU fallback | CPU");
                if(kos_gfx_open(&desc,&win)!=KOS_GFX_OK){r=KOS_GFX_E_UNAVAILABLE;break;}
                retry=1;
            }while(1);
            if(r!=KOS_GFX_OK){failed=1;break;}
            ++frames;++m.n;m.cpu+=t1-t0;m.scene+=td;m.compose+=tc;m.present+=tp;
            if(frames==1||retry){
                uint32_t drawn=0,hash=hash_ref(&drawn);
                kos_printf("gpuscene: reference hash=%x drawn=%u/%u\n",hash,drawn,PANEL_W*H);
                if(info.backend==KOS_G3D_BACKEND_CPU)
                    kos_printf("gpuscene: CPU pair unmatched_pixels=%u (neighbour tolerance) reference_copy_wrong=%u\n",compare_left(),compare_right());
            }
            if(m.n>=32)metrics(&m,&info);
            redraw=0;
        }
        if(kos_user_media_call(KOS_SC_SLEEP_TICKS,8,0,0)!=KOS_SC_OK){failed=1;break;}
    }
    metrics(&m,&info);
    kos_g3d_destroy(&primary);kos_g3d_destroy(&cpu);if(win)kos_gfx_close(win);
    kos_printf("gpuscene: %s frames=%u (Ring 3)\n",failed?"stopped with error":"closed cleanly",frames);
    return failed?2:0;
}
