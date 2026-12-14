#define FARO_TEST
#include "../../../disk/home/examples/faro.c"
#define CHECK(c, code) do { if(!(c)) return (code); } while(0)

int main(int argc,char **argv) {
    FaroGame g; FaroBox patrol; faro_patrol_bounds(0,1,&patrol);
    faro_game_reset(&g,0);
    for(int i=0;i<30;++i) faro_game_update(&g);
    CHECK(g.ground && g.y==(166-FARO_PLAYER_HEIGHT)*FARO_FP && g.vy==0,1);
    g.jump=1; faro_game_update(&g);
    CHECK(!g.ground && g.vy<0,2);
    for(int i=0;i<50;++i) faro_game_update(&g);
    CHECK(g.ground && g.deaths==0,3);

    const int edges[]={156,336,534,715};
    for(unsigned i=0;i<FARO_COUNT(edges);++i) {
        faro_game_reset(&g,0); g.right=1; g.jump=1; g.vx=45;
        g.x=(edges[i]-13)*FARO_FP; g.defeated=15;
        for(int j=0;j<33;++j) faro_game_update(&g);
        CHECK(g.ground && g.x>(edges[i]+46)*FARO_FP && g.deaths==0,4+(int)i);
    }
    faro_game_reset(&g,0); g.x=170*FARO_FP;
    for(int i=0;i<40;++i) faro_game_update(&g);
    CHECK(g.deaths==1 && g.x==20*FARO_FP,8);

    faro_game_reset(&g,0);
    g.x=107*FARO_FP; g.y=103*FARO_FP; g.vy=64; faro_game_update(&g);
    CHECK(g.collected==1,9);
    faro_game_reset(&g,0);
    g.x=patrol.x*FARO_FP; g.y=(154-FARO_PLAYER_HEIGHT-1)*FARO_FP; g.vy=32; faro_game_update(&g);
    CHECK(g.defeated==1 && g.vy<0 && g.deaths==0,10);
    faro_game_reset(&g,0);
    g.x=patrol.x*FARO_FP; faro_game_update(&g);
    CHECK(g.deaths==1,11);

    CHECK(!faro_atlas_load("/missing/faro-art.bmp"),12);
    CHECK(faro_atlas_load(argc>1 ? argv[1] : "disk/home/examples/faro-art.bmp"),13);
    CHECK(!prepare_atlas(ART_SIZE-1),14);
    unsigned char good=atlas[28]; atlas[28]=24;
    CHECK(!prepare_atlas(ART_SIZE),15); atlas[28]=good;
    CHECK(prepare_atlas(ART_SIZE),16);

    faro_fill(0,0,FARO_WIDTH,FARO_HEIGHT,0x123456);
    faro_blit(160,20,16,20,0,0,1,0,1);
    CHECK(faro_pixels()[0]==0x123456 && faro_pixels()[FARO_WIDTH+6]==palette[28],17);
    faro_blit(160,20,16,20,16,0,1,1,1);
    CHECK(faro_pixels()[FARO_WIDTH+25]==palette[28],18);
    faro_blit(160,20,16,20,-7,-5,2,1,1);
    faro_blit(160,20,16,20,FARO_WIDTH-1,FARO_HEIGHT-1,2,1,1);
    backdrop(0,0);
    uint32_t first=faro_pixels()[125*FARO_WIDTH+12];
    backdrop(164,0);
    CHECK(faro_pixels()[125*FARO_WIDTH+12]!=first,19);

    FaroMenu front={0};
    faro_menu_tick(&front,FARO_INTRO_MS-1);
    CHECK(front.screen==FARO_INTRO,20);
    faro_draw_menu(&front,15);
    faro_menu_tick(&front,1);
    CHECK(front.screen==FARO_MENU,21);
    faro_draw_menu(&front,20);
    faro_menu_key(&front,KOS_GFX_KEY_DOWN,&g);
    faro_menu_key(&front,KOS_GFX_KEY_ENTER,&g);
    CHECK(front.screen==FARO_HELP,22);
    faro_draw_menu(&front,20);
    faro_menu_key(&front,KOS_GFX_KEY_ESCAPE,&g);
    faro_menu_key(&front,KOS_GFX_KEY_UP,&g);
    faro_menu_key(&front,KOS_GFX_KEY_ENTER,&g);
    CHECK(front.screen==FARO_PLAY && g.ground && g.deaths==0 && g.facing==1,23);
    faro_draw_game(&g,1);
    CHECK(faro_pixels()[0]==0x11172b && faro_pixels()[149*FARO_WIDTH+24]!=0,24);
    g.x=862*FARO_FP; g.defeated=15; faro_game_update(&g);
    CHECK(g.won,25);
    faro_draw_game(&g,1);
    CHECK(faro_pixels()[66*FARO_WIDTH+66]==0x77a5a4,26);
    faro_menu_key(&front,KOS_GFX_KEY_ESCAPE,&g);
    CHECK(front.screen==FARO_MENU,27);
    faro_menu_key(&front,KOS_GFX_KEY_UP,&g);
    CHECK(front.selected==2,28);
    faro_menu_key(&front,KOS_GFX_KEY_ENTER,&g);
    CHECK(front.screen==FARO_EXIT,29);
    front.screen=FARO_INTRO;
    faro_menu_key(&front,KOS_GFX_KEY_ENTER,&g);
    CHECK(front.screen==FARO_MENU,30);
    return 0;
}
