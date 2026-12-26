/* Only the playback service's public device metadata; no controller registers. */
#include "audio_app_runtime.h"
int main(void) {
    if(kos_argc()!=1){kos_printf("Usage: hdainfo\n");return 1;}
    int32_t count=kos_audio_device_count();
    if(count==0){kos_printf("hdainfo: no PCM output available\n");return 0;}
    if(count<0){kos_printf("hdainfo: PCM inventory unavailable (%d)\n",count);return 1;}
    kos_audio_device_info_t d={0}; d.struct_size=sizeof(d);
    int32_t r=kos_audio_device_info(0,&d);
    if(r<0){kos_printf("hdainfo: PCM inventory unavailable (%d)\n",r);return 1;}
    kos_printf("HDA PCM output (Ring 3)\n%s\n",d.name);
    kos_printf("Device %u; %u channels; preferred %u Hz\n",d.id,d.channels_max,d.preferred.rate);
    kos_printf("S16LE: %s; 44100 Hz: %s; 48000 Hz: %s\n",
        d.formats&KOS_AUDIO_FORMAT_BIT(KOS_AUDIO_FORMAT_S16LE)?"yes":"no",
        d.rates&KOS_AUDIO_RATE_44100?"yes":"no",d.rates&KOS_AUDIO_RATE_48000?"yes":"no");
    return 0;
}
