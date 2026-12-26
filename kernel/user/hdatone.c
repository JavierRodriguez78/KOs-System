/* Bounded diagnostic PCM tone, entirely in Ring 3. */
#include "audio_app_runtime.h"
#include <kos/hda_tone.h>
int main(void) {
    kos_hda_tone_t options;
    if(!kos_hda_tone_parse(kos_argc(),kos_argv(1),kos_argv(2),kos_argv(3),kos_argv(4),&options)){
        kos_printf("Usage: hdatone [HZ [MS [--volume 0..25]]]\n");
        kos_printf("20..20000 Hz; 1..60000 ms; Esc or q stops\n");return 1;
    }
    kos_audio_stream_desc_t d={0}; d.struct_size=sizeof(d); d.abi_version=KOS_AUDIO_ABI_VERSION;
    d.format=(kos_audio_format_t){KOS_AUDIO_FORMAT_S16LE,2,KOS_HDA_TONE_RATE};
    d.buffer_frames=4096;
    memcpy(d.name,"hdatone",sizeof("hdatone"));
    kos_audio_stream_t stream=0;
    int32_t r=kos_audio_open(&d,&stream);
    if(r<0){
        if(r==KOS_AUDIO_E_UNAVAILABLE)kos_printf("hdatone: no PCM output available\n");
        else kos_printf("hdatone: cannot open PCM (%d)\n",r);
        return 1;
    }
    const uint32_t start=audio_app_uptime(), deadline=options.ms+5000u;
    const uint32_t total=options.ms*48u;
    uint32_t queued=0,phase=0;
    int16_t block[512*2];
    kos_printf("hdatone: playing %u Hz at %u percent; Esc or q stops\n",options.hz,options.volume);
    while(queued<total){
        if(audio_app_stop_asked())goto stopped;
        if(audio_app_uptime()-start>=deadline){r=KOS_AUDIO_E_TIMEOUT;goto failed;}
        const uint32_t n=total-queued>512u?512u:total-queued;
        uint32_t next=phase;
        for(uint32_t i=0;i<n;++i){
            block[2*i]=block[2*i+1]=kos_hda_tone_sample(next,queued+i,total,options.volume);
            next+=options.hz;if(next>=KOS_HDA_TONE_RATE)next-=KOS_HDA_TONE_RATE;
        }
        r=kos_audio_write(stream,block,n,0);
        if(r<0)goto failed;
        phase=(phase+(uint32_t)r*options.hz)%KOS_HDA_TONE_RATE;queued+=(uint32_t)r;
        if(!r)kos_sleep_ms(2);
    }
    do {
        if(audio_app_stop_asked())goto stopped;
        if(audio_app_uptime()-start>=deadline){r=KOS_AUDIO_E_TIMEOUT;goto failed;}
        r=kos_audio_drain(stream,0);
        if(r==KOS_AUDIO_E_TIMEOUT)kos_sleep_ms(2);
    }while(r==KOS_AUDIO_E_TIMEOUT);
    if(r<0)goto failed;
    r=kos_audio_close(stream);
    if(r<0){kos_printf("hdatone: close error (%d)\n",r);return 1;}
    kos_printf("hdatone: played %u frames (Ring 3)\n",queued);return 0;
stopped:
    audio_app_abort(stream);
    kos_printf("hdatone: stopped\n");return 2;
failed:
    audio_app_abort(stream);
    kos_printf("hdatone: PCM error (%d)\n",r);return 1;
}
