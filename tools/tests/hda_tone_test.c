#include <assert.h>
#include <stdio.h>
#include <kos/hda_tone.h>
int main(void) {
    kos_hda_tone_t t;
    assert(kos_hda_tone_parse(1,0,0,0,0,&t)&&t.hz==440&&t.ms==2000&&t.volume==10);
    assert(kos_hda_tone_parse(5,"20000","60000","--volume","25",&t));
    assert(kos_hda_tone_parse(5,"20","1","--volume","0",&t));
    assert(!kos_hda_tone_parse(2,"440x",0,0,0,&t));
    assert(!kos_hda_tone_parse(2,"429496729600",0,0,0,&t));
    assert(!kos_hda_tone_parse(2,"19",0,0,0,&t));
    assert(!kos_hda_tone_parse(3,"440","0",0,0,&t));
    assert(!kos_hda_tone_parse(3,"440","60001",0,0,&t));
    assert(!kos_hda_tone_parse(4,"440","100","400",0,&t));
    assert(!kos_hda_tone_parse(5,"440","100","--volume","26",&t));
    assert(!kos_hda_tone_parse(5,"440","100","--volumeX","25",&t));
    for(unsigned i=0;i<48000;++i){
        int16_t v=kos_hda_tone_sample(i,i,48000,25);
        assert(v>=-8191&&v<=8191);
        assert(kos_hda_tone_sample(i,i,48000,0)==0);
    }
    assert(kos_hda_tone_sample(0,0,48000,25)==0);
    assert(kos_hda_tone_sample(47999,47999,48000,25)==0);
    puts("HDA tone: strict arguments, bounded PCM volume and fades PASS");
}
