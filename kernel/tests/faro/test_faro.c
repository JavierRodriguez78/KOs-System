#define FARO_TEST
#include "../../../disk/home/examples/faro.c"
#define CHECK(c, code) do { if(!(c)) return (code); } while(0)

int main(void) {
    Game g; Box patrol; enemy(0,1,&patrol);
    reset(&g,0);
    for(int i=0;i<30;++i) update(&g);
    CHECK(g.ground && g.y==(166-PH)*FP && g.vy==0,1);
    g.jump=1; update(&g);
    CHECK(!g.ground && g.vy<0,2);
    for(int i=0;i<50;++i) update(&g);
    CHECK(g.ground && g.deaths==0,3);

    const int edges[]={156,336,534,715};
    for(unsigned i=0;i<COUNT(edges);++i) {
        reset(&g,0); g.right=1; g.jump=1; g.vx=45;
        g.x=(edges[i]-13)*FP; g.defeated=15;
        for(int j=0;j<33;++j) update(&g);
        CHECK(g.ground && g.x>(edges[i]+46)*FP && g.deaths==0,4+(int)i);
    }
    reset(&g,0); g.x=170*FP;
    for(int i=0;i<40;++i) update(&g);
    CHECK(g.deaths==1 && g.x==20*FP,8);

    reset(&g,0);
    g.x=107*FP; g.y=103*FP; g.vy=64; update(&g);
    CHECK(g.gems==1,9);
    reset(&g,0);
    g.x=patrol.x*FP; g.y=(154-PH-1)*FP; g.vy=32; update(&g);
    CHECK(g.defeated==1 && g.vy<0 && g.deaths==0,10);
    reset(&g,0);
    g.x=patrol.x*FP; update(&g);
    CHECK(g.deaths==1,11);

    reset(&g,0);
    draw(&g,1);
    CHECK(frame[0]==0x11172b && frame[170*W+20]==0x439c9b,12);
    g.x=862*FP; g.defeated=15; update(&g);
    CHECK(g.won,13);
    draw(&g,1);
    CHECK(frame[66*W+66]==0x7ce0be,14);
    return 0;
}
