#ifndef KOS_AUDIO_H
#define KOS_AUDIO_H

/* KOs audio API for applications: PCM playback streams.
 *
 * A program opens a stream on an output device, writes PCM frames into it
 * and the audio service plays them. The service copies the frames: it never
 * keeps the program's pointer. Programs see no controller registers, DMA
 * addresses or driver types. It works with or without the graphical desktop.
 *
 * This header is plain C and depends only on fixed-size integer types. It is
 * the whole public contract; see kernel/docs/audio_api.md for the full
 * specification (units, states, blocking rules, concurrency, errors).
 *
 * ABI rules (ELF32, i386, cdecl), as for <kos/gfx.h>:
 *   - Every structure has a fixed size and layout, checked below.
 *   - Fields and constants are only ever appended; existing ones are never
 *     reordered, resized or given a new meaning. Callers say which size they
 *     built against in `struct_size`; `reserved` fields must be 0 on input
 *     and are 0 on output until a later version gives them a meaning.
 *   - KOS_AUDIO_ABI_VERSION goes up when something is appended. The service
 *     accepts every version up to its own.
 *   - No 64-bit integer types: counters that need more than 32 bits are split
 *     into _lo/_hi halves, so compilers without long long (kcc) can use it.
 *
 * Legacy programs link the full API. Isolated programs use the supported
 * subset through <kos/user_media.h> instead of the legacy API table. */

#include <lib/libc/stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Version ------------------------------------------------------------ */

#define KOS_AUDIO_ABI_VERSION 2u   /* 2: volume and mute (kos_audio_set_volume...) */

/* ---- Handles ------------------------------------------------------------ */

/* Opaque stream handle. 0 is never a valid stream. A handle is only valid in
   the process that opened it and until it is closed; afterwards the API
   refuses it with KOS_AUDIO_E_HANDLE, even if a new stream reuses its slot. */
typedef uint32_t kos_audio_stream_t;

#define KOS_AUDIO_NO_STREAM       0u

/* Device ids come from kos_audio_device_info(). 0 always means "the default
   output device", whichever it is when the stream is opened. */
#define KOS_AUDIO_DEFAULT_DEVICE  0u

/* ---- Return codes ------------------------------------------------------- */

/* Functions return KOS_AUDIO_OK (0) or a non-negative count on success, and
   one of these negative codes on failure. New codes may be appended; treat
   any other negative value as a generic failure. */
#define KOS_AUDIO_OK               0
#define KOS_AUDIO_E_INVALID       (-1)  /* bad argument: null pointer, bad size, reserved field set... */
#define KOS_AUDIO_E_UNAVAILABLE   (-2)  /* no output device, or no such device id */
#define KOS_AUDIO_E_NO_MEMORY     (-3)  /* the service could not allocate the stream buffer */
#define KOS_AUDIO_E_LIMIT         (-4)  /* too many streams for this process or the device */
#define KOS_AUDIO_E_HANDLE        (-5)  /* stale handle, or a stream of another process */
#define KOS_AUDIO_E_UNSUPPORTED   (-6)  /* sample format, channels, rate, flag or ABI version not offered */
#define KOS_AUDIO_E_TIMEOUT       (-7)  /* kos_audio_drain(): the queue had not finished playing */
#define KOS_AUDIO_E_STOPPED       (-8)  /* kos_audio_drain(): another thread stopped the stream meanwhile */
#define KOS_AUDIO_E_DEVICE        (-9)  /* the device failed or went away; only close remains useful */

/* ---- Timeouts ----------------------------------------------------------- */

/* Calls that can wait take a timeout in milliseconds: 0 never waits,
   KOS_AUDIO_FOREVER waits as long as needed. Waiting only sleeps the calling
   thread; the audio service and the desktop keep running. */
#define KOS_AUDIO_FOREVER         0xFFFFFFFFu

/* ---- Limits ------------------------------------------------------------- */

#define KOS_AUDIO_MAX_STREAMS     4u      /* open streams per process */
#define KOS_AUDIO_DEVICE_STREAMS  8u      /* open streams on a device, all processes */
#define KOS_AUDIO_NAME_MAX        32u     /* bytes in name[], NUL included */
#define KOS_AUDIO_MAX_CHANNELS    2u
#define KOS_AUDIO_BUFFER_MIN      256u    /* frames a stream buffer can hold, at least */
#define KOS_AUDIO_BUFFER_MAX      96000u  /* ... and at most (2 s at 48 kHz) */

/* ---- Sample formats ----------------------------------------------------- */

/* Signed 16-bit little-endian samples. A frame holds one sample per channel,
   interleaved: stereo is L, R, L, R... Silence is 0. */
#define KOS_AUDIO_FORMAT_S16LE    1u

/* Bit of a sample format in kos_audio_device_info_t.formats */
#define KOS_AUDIO_FORMAT_BIT(f)   (1u << (f))

/* Sample rates a device offers (kos_audio_device_info_t.rates). Streams give
   their rate in Hz (kos_audio_format_t.rate). A device plays at one rate,
   its preferred.rate; a stream at the other offered rate is converted by the
   service (linear interpolation): same duration and pitch, no step between
   writes. Its counts (played, queued, delay) stay in its own frames; while
   it plays, "played" may lag the sound by a frame. */
#define KOS_AUDIO_RATE_44100      0x01u
#define KOS_AUDIO_RATE_48000      0x02u

/* Bytes in one frame of a format: channels * bytes per sample */
#define KOS_AUDIO_FRAME_BYTES(fmt) ((fmt).channels * 2u)

/* A PCM format. In a request, a field left 0 takes the device's preferred
   value; the format the stream got is reported by kos_audio_stream_info(). */
typedef struct kos_audio_format {
    uint32_t sample_format;  /* KOS_AUDIO_FORMAT_* */
    uint32_t channels;       /* 1..KOS_AUDIO_MAX_CHANNELS */
    uint32_t rate;           /* frames per second (Hz), e.g. 48000 */
} kos_audio_format_t;

/* ---- Devices ------------------------------------------------------------ */

#define KOS_AUDIO_DEV_OUTPUT      0x01u  /* can play */
#define KOS_AUDIO_DEV_DEFAULT     0x02u  /* the one KOS_AUDIO_DEFAULT_DEVICE picks */

typedef struct kos_audio_device_info {
    uint32_t           struct_size;   /* sizeof(kos_audio_device_info_t), set by the caller */
    uint32_t           id;            /* non-zero; pass it in kos_audio_stream_desc_t.device */
    uint32_t           flags;         /* KOS_AUDIO_DEV_* */
    uint32_t           formats;       /* KOS_AUDIO_FORMAT_BIT() of each sample format offered */
    uint32_t           rates;         /* KOS_AUDIO_RATE_* offered */
    uint32_t           channels_max;  /* streams may use 1..channels_max */
    kos_audio_format_t preferred;     /* what a request of zeros gets */
    uint32_t           reserved[4];
    char               name[KOS_AUDIO_NAME_MAX]; /* "Intel HDA analog out", NUL-terminated */
} kos_audio_device_info_t;

/* ---- Opening a stream --------------------------------------------------- */

typedef struct kos_audio_stream_desc {
    uint32_t           struct_size;   /* sizeof(kos_audio_stream_desc_t) */
    uint32_t           abi_version;   /* KOS_AUDIO_ABI_VERSION */
    uint32_t           device;        /* id, or KOS_AUDIO_DEFAULT_DEVICE */
    kos_audio_format_t format;        /* requested; zero fields = device's preferred */
    uint32_t           flags;         /* none defined yet: must be 0 */
    uint32_t           buffer_frames; /* stream buffer size wanted: 0 = default; clamped to
                                         KOS_AUDIO_BUFFER_MIN..MAX. Bigger is safer, smaller
                                         has less latency. */
    uint32_t           start_frames;  /* queued frames that start playback: 0 = default (one
                                         period); clamped to the buffer size */
    uint32_t           reserved[4];
    char               name[KOS_AUDIO_NAME_MAX]; /* shown by mixers; NUL-terminated, may be empty */
} kos_audio_stream_desc_t;

/* What a stream got: fixed for its whole life. */
typedef struct kos_audio_stream_info {
    uint32_t           struct_size;   /* sizeof(kos_audio_stream_info_t), set by the caller */
    uint32_t           device;        /* actual device id (never KOS_AUDIO_DEFAULT_DEVICE) */
    kos_audio_format_t format;        /* format the program writes in */
    uint32_t           buffer_frames; /* frames the stream buffer holds */
    uint32_t           period_frames; /* the service takes frames in blocks of about this size */
    uint32_t           start_frames;  /* queued frames that start playback */
    uint32_t           reserved[4];
} kos_audio_stream_info_t;

/* ---- State -------------------------------------------------------------- */

#define KOS_AUDIO_STATE_STOPPED   1u  /* not playing; queued frames wait for start_frames */
#define KOS_AUDIO_STATE_PLAYING   2u  /* playing; an empty queue plays silence (an underrun) */
#define KOS_AUDIO_STATE_DRAINING  3u  /* playing what is queued, then STOPPED */
#define KOS_AUDIO_STATE_ERROR     4u  /* the device failed: KOS_AUDIO_E_DEVICE from now on */

typedef struct kos_audio_status {
    uint32_t struct_size;     /* sizeof(kos_audio_status_t), set by the caller */
    uint32_t state;           /* KOS_AUDIO_STATE_* */
    uint32_t queued_frames;   /* written and not yet played */
    uint32_t free_frames;     /* buffer_frames - queued_frames: what a write accepts now */
    uint32_t played_lo;       /* frames played since open (64-bit, split): only frames */
    uint32_t played_hi;       /*   the program wrote, not underrun silence */
    uint32_t underruns;       /* times the queue ran dry while PLAYING */
    uint32_t delay_frames;    /* about how long until a frame written now is heard */
    uint32_t reserved[4];
} kos_audio_status_t;

/* ---- Functions ---------------------------------------------------------- */

/* Number of audio devices (0 when there is none: text mode included, the API
   does not need the desktop). */
int32_t kos_audio_device_count(void);

/* Describe device `index` (0..count-1). out->struct_size must be set. */
int32_t kos_audio_device_info(uint32_t index, kos_audio_device_info_t* out);

/* Open a playback stream. On success writes the handle to *out and returns
   KOS_AUDIO_OK; the stream starts STOPPED with an empty queue. A format the
   device cannot take returns KOS_AUDIO_E_UNSUPPORTED (no silent fallback).
   Streams still open when the process ends are closed for it. */
int32_t kos_audio_open(const kos_audio_stream_desc_t* desc, kos_audio_stream_t* out);

/* The format, buffer and period the stream got. out->struct_size must be set. */
int32_t kos_audio_stream_info(kos_audio_stream_t stream, kos_audio_stream_info_t* out);

/* Queue `frames` whole frames from `data` (frames * frame bytes, in the
   stream's format; frames <= 0x7FFFFFFF). Returns how many were queued:
   - timeout 0: as many as fit now (maybe 0), never waits;
   - otherwise waits for space until all are queued or the timeout ends,
     and returns the frames queued by then (maybe fewer than asked);
   - returns early with the count so far if another thread stops or closes
     the stream (close: KOS_AUDIO_E_HANDLE if nothing was queued).
   The data is copied before the call returns. The stream starts playing by
   itself once start_frames are queued; a write after kos_audio_stop() or a
   finished drain starts it again the same way. */
int32_t kos_audio_write(kos_audio_stream_t stream, const void* data, uint32_t frames, uint32_t timeout_ms);

/* Fill *out with the stream's state and counters. Never waits. */
int32_t kos_audio_status(kos_audio_stream_t stream, kos_audio_status_t* out);

/* Wait until at least `min_free` frames of buffer are free (1..buffer_frames,
   else KOS_AUDIO_E_INVALID). Returns the free frames, or 0 if the timeout
   ended first. A stream that is not playing frees no space: waiting on it
   only returns at the timeout, unless enough is already free. */
int32_t kos_audio_wait(kos_audio_stream_t stream, uint32_t min_free, uint32_t timeout_ms);

/* Drain: play everything queued, then stop. Starts playback if the queue
   had not reached start_frames. Returns KOS_AUDIO_OK once the queue has been
   played (STOPPED), KOS_AUDIO_E_TIMEOUT if the timeout ended first (the
   drain goes on; call again to keep waiting), or KOS_AUDIO_E_STOPPED if
   another thread called kos_audio_stop() meanwhile. Frames written during a
   drain are played as part of it. */
int32_t kos_audio_drain(kos_audio_stream_t stream, uint32_t timeout_ms);

/* Stop: discard everything queued and silence the stream at once (at most
   one period already handed to the hardware may still be heard). The stream
   stays open, STOPPED and empty. Contrast with kos_audio_drain(), which
   plays what is queued first. */
int32_t kos_audio_stop(kos_audio_stream_t stream);

/* Close: like kos_audio_stop(), then free the stream. The handle is invalid
   afterwards. To let queued sound finish, drain before closing. */
int32_t kos_audio_close(kos_audio_stream_t stream);

/* ---- Volume (ABI version 2) --------------------------------------------- */

/* Volume is a linear gain: KOS_AUDIO_VOLUME_UNITY plays the samples as
   written, 0 is silence, half of it is about -6 dB. It never amplifies.
   Mute silences without losing the volume. A stream's sound is scaled by
   its own volume and by the device's master volume; the mix of all streams
   is clipped to the 16-bit range (saturation). Changes are heard within
   about one period. A stream opens at unity, not muted; the master volume
   is shared by every program and lasts until the system restarts. */
#define KOS_AUDIO_VOLUME_UNITY    0x10000u

/* Set a stream's volume (0..KOS_AUDIO_VOLUME_UNITY) and mute (0 or 1). */
int32_t kos_audio_set_volume(kos_audio_stream_t stream, uint32_t volume, uint32_t muted);

/* Read them back; either pointer may be null. */
int32_t kos_audio_get_volume(kos_audio_stream_t stream, uint32_t* volume, uint32_t* muted);

/* The same for a whole device (an id, or KOS_AUDIO_DEFAULT_DEVICE): every
   stream on it, from any process. */
int32_t kos_audio_set_master_volume(uint32_t device, uint32_t volume, uint32_t muted);
int32_t kos_audio_get_master_volume(uint32_t device, uint32_t* volume, uint32_t* muted);

/* ---- Layout checks (i386 ELF32) ----------------------------------------- */

#if defined(__i386__) && !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define KOS_AUDIO__CHECK(c, m) _Static_assert(c, m)
#elif defined(__i386__) && defined(__cplusplus) && __cplusplus >= 201103L
#define KOS_AUDIO__CHECK(c, m) static_assert(c, m)
#endif

#ifdef KOS_AUDIO__CHECK
KOS_AUDIO__CHECK(sizeof(kos_audio_stream_t) == 4, "kos_audio_stream_t must be 4 bytes");
KOS_AUDIO__CHECK(sizeof(kos_audio_format_t) == 12, "kos_audio_format_t layout changed");
KOS_AUDIO__CHECK(sizeof(kos_audio_device_info_t) == 84, "kos_audio_device_info_t layout changed");
KOS_AUDIO__CHECK(sizeof(kos_audio_stream_desc_t) == 84, "kos_audio_stream_desc_t layout changed");
KOS_AUDIO__CHECK(sizeof(kos_audio_stream_info_t) == 48, "kos_audio_stream_info_t layout changed");
KOS_AUDIO__CHECK(sizeof(kos_audio_status_t) == 48, "kos_audio_status_t layout changed");
#undef KOS_AUDIO__CHECK
#endif

#ifdef __cplusplus
}
#endif

#endif /* KOS_AUDIO_H */
