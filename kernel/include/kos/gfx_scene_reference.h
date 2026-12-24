#ifndef KOS_GFX_SCENE_REFERENCE_H
#define KOS_GFX_SCENE_REFERENCE_H
#include <kos/gfx3d.h>

// Shared scene description: the same cube, intersecting triangle, tilted
// textured floor and tinted wall verified by VirGL's boot pixel comparison.
// These are scene data and calls, not a second renderer.
#define KOS_SCENE_BACKGROUND 0x101828u
#define KOS_SCENE_DRAWS 4u
#define KOS_SCENE_TEXELS 8u
#define KOS_SCENE_BOOT_ANGLE 5000
#define SC_FX(x) ((kos_fx)((x)*65536/100))
#define SC_P SC_FX(80)
#define SC_N (-SC_P)
#define SC_I KOS_FX_ONE
#define SC_F0 SC_FX(-50)
#define SC_F1 SC_FX(100)
#define SC_W0 SC_FX(-230)
#define SC_W1 SC_FX(230)
#define SC_WB SC_FX(-110)
#define SC_WT SC_FX(150)
#define SC_WZ SC_FX(-220)
#define SC_T2 (2*SC_I)

static const kos_g3d_vertex_t kos_scene_cube[24] = {            // each face from its top left corner, seen from outside
    { SC_N, SC_P, SC_P, 0, 0, 0 }, { SC_P, SC_P, SC_P, SC_I, 0, 0 }, { SC_P, SC_N, SC_P, SC_I, SC_I, 0 }, { SC_N, SC_N, SC_P, 0, SC_I, 0 },
    { SC_P, SC_P, SC_P, 0, 0, 0 }, { SC_P, SC_P, SC_N, SC_I, 0, 0 }, { SC_P, SC_N, SC_N, SC_I, SC_I, 0 }, { SC_P, SC_N, SC_P, 0, SC_I, 0 },
    { SC_N, SC_P, SC_N, 0, 0, 0 }, { SC_P, SC_P, SC_N, SC_I, 0, 0 }, { SC_P, SC_P, SC_P, SC_I, SC_I, 0 }, { SC_N, SC_P, SC_P, 0, SC_I, 0 },
    { SC_P, SC_P, SC_N, 0, 0, 0 }, { SC_N, SC_P, SC_N, SC_I, 0, 0 }, { SC_N, SC_N, SC_N, SC_I, SC_I, 0 }, { SC_P, SC_N, SC_N, 0, SC_I, 0 },
    { SC_N, SC_P, SC_N, 0, 0, 0 }, { SC_N, SC_P, SC_P, SC_I, 0, 0 }, { SC_N, SC_N, SC_P, SC_I, SC_I, 0 }, { SC_N, SC_N, SC_N, 0, SC_I, 0 },
    { SC_N, SC_N, SC_P, 0, 0, 0 }, { SC_P, SC_N, SC_P, SC_I, 0, 0 }, { SC_P, SC_N, SC_N, SC_I, SC_I, 0 }, { SC_N, SC_N, SC_N, 0, SC_I, 0 },
};
// Through the cube, seen from both sides as it turns
static const kos_g3d_vertex_t kos_scene_blade[3] = {
    { SC_FX(-190), SC_FX(-60), SC_FX(30), 0, 0, 0xFF2020 },
    { SC_FX(190), SC_FX(-40), SC_FX(-30), 0, 0, 0x20FF20 },
    { SC_FX(10), SC_FX(150), SC_FX(40), 0, 0, 0x2020FF },
};
// Tilted away from the viewer. Its texture repeats, and starts below zero

static const kos_g3d_vertex_t kos_scene_floor[6] = {
    { SC_FX(-250), SC_FX(-110), SC_FX(-250), SC_F0, SC_F0, 0 }, { SC_FX(-250), SC_FX(-110), SC_FX(170), SC_F0, SC_F1, 0 },
    { SC_FX(250), SC_FX(-110), SC_FX(170), SC_F1, SC_F1, 0 },
    { SC_FX(-250), SC_FX(-110), SC_FX(-250), SC_F0, SC_F0, 0 }, { SC_FX(250), SC_FX(-110), SC_FX(170), SC_F1, SC_F1, 0 },
    { SC_FX(250), SC_FX(-110), SC_FX(-250), SC_F1, SC_F0, 0 },
};
// Behind the cube, textured and tinted (KOS_G3D_TEXTURE_MODULATE): warm at
// the top left, cool at the top right, grey at the bottom

static const kos_g3d_vertex_t kos_scene_wall[6] = {
    { SC_W0, SC_WT, SC_WZ, 0, 0, 0xFFA040 }, { SC_W0, SC_WB, SC_WZ, 0, SC_T2, 0x808080 }, { SC_W1, SC_WB, SC_WZ, SC_T2, SC_T2, 0x606060 },
    { SC_W0, SC_WT, SC_WZ, 0, 0, 0xFFA040 }, { SC_W1, SC_WB, SC_WZ, SC_T2, SC_T2, 0x606060 }, { SC_W1, SC_WT, SC_WZ, SC_T2, 0, 0x40C0FF },
};

typedef struct kos_scene_draw {
    const kos_g3d_mat4_t* mvp;
    uint32_t cull;
    const kos_g3d_texture_t* texture;
    const kos_g3d_vertex_t* vertices;
    uint32_t vertex_count;
    const uint16_t* indices;
    uint32_t index_count;
    uint32_t modulate;
} kos_scene_draw_t;
typedef struct kos_scene_calls {
    kos_g3d_mat4_t mvp[2];
    uint16_t indices[36];
    uint32_t texels[KOS_SCENE_TEXELS*KOS_SCENE_TEXELS];
    kos_g3d_texture_t texture;
    kos_scene_draw_t draw[KOS_SCENE_DRAWS];
} kos_scene_calls_t;

static inline kos_scene_draw_t kos_scene_call(const kos_g3d_mat4_t* mvp,uint32_t cull,
    const kos_g3d_texture_t* tex,const kos_g3d_vertex_t* vertices,uint32_t vc,
    const uint16_t* indices,uint32_t ic,uint32_t modulate) {
    kos_scene_draw_t d={mvp,cull,tex,vertices,vc,indices,ic,modulate};return d;
}
static inline void kos_scene_prepare(kos_scene_calls_t* c,int32_t angle) {
    for(uint32_t y=0;y<KOS_SCENE_TEXELS;++y)for(uint32_t x=0;x<KOS_SCENE_TEXELS;++x){
        uint32_t tint=(x<4?0x700000u:0x006000u)|(y<4?0x000070u:0x300030u);
        c->texels[y*KOS_SCENE_TEXELS+x]=((x/2+y/2)&1)?0xE8E8D8u:tint;
    }
    c->texels[0]=c->texels[1]=0xF0A000u;
    c->texture.pixels=c->texels;c->texture.width=c->texture.height=KOS_SCENE_TEXELS;
    c->texture.stride=KOS_SCENE_TEXELS*4;
    for(uint32_t f=0;f<6;++f){
        static const uint8_t corner[6]={0,3,2,0,2,1};
        for(uint32_t k=0;k<6;++k)c->indices[f*6+k]=(uint16_t)(f*4+corner[k]);
    }
    const kos_g3d_vec3_t eye={0,SC_FX(140),SC_FX(420)},at={0,SC_FX(-10),0},up={0,SC_I,0};
    kos_g3d_mat4_t view,projection,turn,tilt;
    kos_g3d_mat4_look_at(&view,&eye,&at,&up);
    kos_g3d_mat4_perspective(&projection,KOS_G3D_DEG(50),SC_FX(133),SC_FX(100),SC_FX(2000));
    kos_g3d_mat4_mul(&c->mvp[0],&projection,&view);
    kos_g3d_mat4_rotate_y(&turn,angle);
    kos_g3d_mat4_rotate_x(&tilt,angle/2);
    kos_g3d_mat4_mul(&turn,&turn,&tilt);
    kos_g3d_mat4_mul(&c->mvp[1],&c->mvp[0],&turn);
    c->draw[0]=kos_scene_call(&c->mvp[1],KOS_G3D_CULL_BACK,&c->texture,kos_scene_cube,24,c->indices,36,0);
    c->draw[1]=kos_scene_call(&c->mvp[0],KOS_G3D_CULL_NONE,0,kos_scene_blade,3,0,0,0);
    c->draw[2]=kos_scene_call(&c->mvp[0],KOS_G3D_CULL_BACK,&c->texture,kos_scene_floor,6,0,0,0);
    c->draw[3]=kos_scene_call(&c->mvp[0],KOS_G3D_CULL_BACK,&c->texture,kos_scene_wall,6,0,0,1);
}

// Execute the shared calls through libgfx3d, optionally mapping clip space
// into the left half of a comparison surface. The actual renderer is selected
// by that context, never by this code.
static inline int32_t kos_scene_render(kos_g3d_context_t* ctx,const kos_scene_calls_t* c,
                                      const kos_g3d_mat4_t* clip) {
    int32_t r=kos_g3d_clear(ctx,KOS_G3D_CLEAR_COLOR|KOS_G3D_CLEAR_DEPTH,KOS_SCENE_BACKGROUND);
    for(uint32_t i=0;i<KOS_SCENE_DRAWS&&r==KOS_GFX_OK;++i) {
        const kos_scene_draw_t* d=&c->draw[i];
        kos_g3d_mat4_t m;
        const kos_g3d_mat4_t* model=d->mvp;
        if(clip){kos_g3d_mat4_mul(&m,clip,model);model=&m;}
        if((r=kos_g3d_set_model(ctx,model))!=KOS_GFX_OK ||
           (r=kos_g3d_set_cull(ctx,d->cull))!=KOS_GFX_OK ||
           (r=kos_g3d_set_texture(ctx,d->texture))!=KOS_GFX_OK ||
           (r=kos_g3d_set_texture_mode(ctx,d->modulate?KOS_G3D_TEXTURE_MODULATE:KOS_G3D_TEXTURE_REPLACE))!=KOS_GFX_OK)break;
        r=d->indices?kos_g3d_draw_indexed(ctx,d->vertices,d->vertex_count,d->indices,d->index_count):
            kos_g3d_draw_triangles(ctx,d->vertices,d->vertex_count);
    }
    return r;
}
#undef SC_FX
#undef SC_P
#undef SC_N
#undef SC_I
#undef SC_F0
#undef SC_F1
#undef SC_W0
#undef SC_W1
#undef SC_WB
#undef SC_WT
#undef SC_WZ
#undef SC_T2
#endif
