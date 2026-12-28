/* Host-only CPU reference for #310. Not a GPU capture or native driver. */
#include <kos/gfx_scene_reference.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 200u
#define H 150u
#define N (W*H)
static uint32_t color[N],depth[N];
static kos_g3d_context_t ctx;
static kos_scene_calls_t scene;
static const kos_g3d_target_t target={color,W,H,W*4};
static const kos_g3d_options_t software={sizeof software,KOS_G3D_MODE_SOFTWARE,0};

static int open_cpu(void) {
    memset(&ctx,0,sizeof ctx);
    kos_g3d_backend_info_t info={0};
    info.struct_size=sizeof info;
    return kos_g3d_init_ex(&ctx,&target,depth,sizeof depth,&software,&info)==KOS_GFX_OK &&
           info.backend==KOS_G3D_BACKEND_CPU;
}
static int save(const char* dir,const char* name) {
    char path[4096];
    int written=snprintf(path,sizeof path,"%s/%s.ppm",dir,name);
    if(written<0||(size_t)written>=sizeof path)return 0;
    FILE* f=fopen(path,"wbx");
    if(!f)return 0;
    int ok=fprintf(f,"P6\n%u %u\n255\n",W,H)>0;
    unsigned drawn=0;
    for(unsigned i=0;i<N&&ok;++i) {
        uint32_t p=color[i]&0xffffffu;
        unsigned char rgb[3]={(unsigned char)(p>>16),(unsigned char)(p>>8),(unsigned char)p};
        if(p!=KOS_SCENE_BACKGROUND)++drawn;
        ok=fwrite(rgb,1,3,f)==3;
    }
    if(fclose(f)!=0)ok=0;
    printf("%s: CPU reference, %u/%u drawn\n",name,drawn,N);
    return ok&&drawn>N/8&&drawn<N;
}
static int triangle(void) {
    const kos_g3d_vertex_t t[3]={
        {-KOS_FX_RATIO(3,4),-KOS_FX_RATIO(3,4),KOS_FX_HALF,0,0,0xe03020},
        { KOS_FX_RATIO(3,4),-KOS_FX_RATIO(3,4),KOS_FX_HALF,0,0,0xe03020},
        {0,KOS_FX_RATIO(3,4),KOS_FX_HALF,0,0,0xe03020}
    };
    return kos_g3d_clear(&ctx,KOS_G3D_CLEAR_COLOR|KOS_G3D_CLEAR_DEPTH,KOS_SCENE_BACKGROUND)==KOS_GFX_OK &&
           kos_g3d_set_cull(&ctx,KOS_G3D_CULL_NONE)==KOS_GFX_OK &&
           kos_g3d_draw_triangles(&ctx,t,3)==KOS_GFX_OK;
}
static int draw_scene(int32_t angle) {
    kos_scene_prepare(&scene,angle);
    return kos_scene_render(&ctx,&scene,NULL)==KOS_GFX_OK;
}
int main(int argc,char** argv) {
    if(argc!=2){fprintf(stderr,"usage: native_scene_reference OUTPUT_DIRECTORY\n");return 2;}
    if(!open_cpu())return 1;
    int ok=triangle()&&save(argv[1],"triangle")&&
           draw_scene(KOS_SCENE_BOOT_ANGLE)&&save(argv[1],"scene")&&
           draw_scene(KOS_SCENE_BOOT_ANGLE+KOS_G3D_TURN/4)&&save(argv[1],"scene-alternate");
    kos_g3d_destroy(&ctx);
    if(!ok||!open_cpu())return 1;
    ok=draw_scene(KOS_SCENE_BOOT_ANGLE)&&save(argv[1],"scene-recreated");
    kos_g3d_destroy(&ctx);
    return ok?0:1;
}
