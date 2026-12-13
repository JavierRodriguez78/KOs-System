/* Minimal <kos/audio.h> program: one second of a 440 Hz tone on the default
 * output, then drain and close.
 *
 * Compiled only (target audio_example) with the applications' flags and
 * -Werror, to keep the header usable from C as specified in
 * kernel/docs/audio_api.md; the service behind it comes with #34. It uses
 * integer arithmetic only (no FPU, no long long), as kcc programs must. */

#include <kos/audio.h>

#define RATE 48000u
#define CHUNK 480u   /* 10 ms of frames per write */

/* A triangle wave: a sine needs floating point or a table, and this is only
   about how a program drives a stream. */
static int16_t triangle(uint32_t phase) {      /* phase: 0..65535 per period */
    int32_t v = (int32_t)(phase >> 2);          /* 0..16383 */
    if (phase < 32768u) v = v * 2 - 8192;       /* -8192..+8192 rising */
    else v = 24576 - v * 2;                     /* +8192..-8192 falling */
    return (int16_t)v;
}

int audio_example_main(void);

int audio_example_main(void) {
    if (kos_audio_device_count() <= 0) return 1;            /* no sound card */

    kos_audio_stream_desc_t d;
    uint8_t* p = (uint8_t*)&d;
    for (uint32_t i = 0; i < sizeof d; ++i) p[i] = 0;        /* reserved fields must be 0 */
    d.struct_size = sizeof d;
    d.abi_version = KOS_AUDIO_ABI_VERSION;
    d.device = KOS_AUDIO_DEFAULT_DEVICE;
    d.format.sample_format = KOS_AUDIO_FORMAT_S16LE;
    d.format.channels = 2;
    d.format.rate = RATE;
    d.buffer_frames = RATE / 10;                            /* 100 ms */

    kos_audio_stream_t s;
    if (kos_audio_open(&d, &s) != KOS_AUDIO_OK) return 1;

    kos_audio_stream_info_t info;
    info.struct_size = sizeof info;
    if (kos_audio_stream_info(s, &info) != KOS_AUDIO_OK) { kos_audio_close(s); return 1; }

    static int16_t buf[CHUNK * 2];
    const uint32_t step = 440u * 65536u / RATE;              /* phase step per frame */
    uint32_t phase = 0;
    for (uint32_t done = 0; done < RATE; done += CHUNK) {
        for (uint32_t i = 0; i < CHUNK; ++i) {
            const int16_t v = triangle(phase & 0xFFFFu);
            buf[i * 2] = v;                                  /* left */
            buf[i * 2 + 1] = v;                              /* right */
            phase += step;
        }
        /* Blocks until the whole chunk is queued (the stream starts by itself). */
        if (kos_audio_write(s, buf, CHUNK, KOS_AUDIO_FOREVER) != (int32_t)CHUNK) break;
    }

    kos_audio_status_t st;
    st.struct_size = sizeof st;
    (void)kos_audio_status(s, &st);

    /* Let the queued sound finish (kos_audio_stop() would cut it), then close. */
    (void)kos_audio_drain(s, 2000);
    kos_audio_close(s);
    return st.underruns == 0 ? 0 : 2;
}
