/* Compile-time check of the <kos/audio.h> ABI on i386 (ELF32).
 *
 * Built as part of the normal build (target audio_abi_check) with -Werror.
 * It includes nothing but the public header, so it also proves that a C
 * program compiles against the API without any driver type. Nothing here is
 * linked or run.
 *
 * If one of these fails, an existing field was moved or resized: that breaks
 * every program already built. Append new fields at the end instead and bump
 * KOS_AUDIO_ABI_VERSION (see kernel/docs/audio_api.md). */

#include <kos/audio.h>

#define CHECK(c) _Static_assert(c, #c)
#define OFF(t, f) __builtin_offsetof(t, f)

CHECK(sizeof(void*) == 4);
CHECK(KOS_AUDIO_ABI_VERSION == 2u);

CHECK(sizeof(kos_audio_stream_t) == 4);

CHECK(sizeof(kos_audio_format_t) == 12);
CHECK(OFF(kos_audio_format_t, sample_format) == 0);
CHECK(OFF(kos_audio_format_t, channels) == 4);
CHECK(OFF(kos_audio_format_t, rate) == 8);

CHECK(sizeof(kos_audio_device_info_t) == 84);
CHECK(OFF(kos_audio_device_info_t, struct_size) == 0);
CHECK(OFF(kos_audio_device_info_t, id) == 4);
CHECK(OFF(kos_audio_device_info_t, flags) == 8);
CHECK(OFF(kos_audio_device_info_t, formats) == 12);
CHECK(OFF(kos_audio_device_info_t, rates) == 16);
CHECK(OFF(kos_audio_device_info_t, channels_max) == 20);
CHECK(OFF(kos_audio_device_info_t, preferred) == 24);
CHECK(OFF(kos_audio_device_info_t, reserved) == 36);
CHECK(OFF(kos_audio_device_info_t, name) == 52);

CHECK(sizeof(kos_audio_stream_desc_t) == 84);
CHECK(OFF(kos_audio_stream_desc_t, struct_size) == 0);
CHECK(OFF(kos_audio_stream_desc_t, abi_version) == 4);
CHECK(OFF(kos_audio_stream_desc_t, device) == 8);
CHECK(OFF(kos_audio_stream_desc_t, format) == 12);
CHECK(OFF(kos_audio_stream_desc_t, flags) == 24);
CHECK(OFF(kos_audio_stream_desc_t, buffer_frames) == 28);
CHECK(OFF(kos_audio_stream_desc_t, start_frames) == 32);
CHECK(OFF(kos_audio_stream_desc_t, reserved) == 36);
CHECK(OFF(kos_audio_stream_desc_t, name) == 52);

CHECK(sizeof(kos_audio_stream_info_t) == 48);
CHECK(OFF(kos_audio_stream_info_t, struct_size) == 0);
CHECK(OFF(kos_audio_stream_info_t, device) == 4);
CHECK(OFF(kos_audio_stream_info_t, format) == 8);
CHECK(OFF(kos_audio_stream_info_t, buffer_frames) == 20);
CHECK(OFF(kos_audio_stream_info_t, period_frames) == 24);
CHECK(OFF(kos_audio_stream_info_t, start_frames) == 28);
CHECK(OFF(kos_audio_stream_info_t, reserved) == 32);

CHECK(sizeof(kos_audio_status_t) == 48);
CHECK(OFF(kos_audio_status_t, struct_size) == 0);
CHECK(OFF(kos_audio_status_t, state) == 4);
CHECK(OFF(kos_audio_status_t, queued_frames) == 8);
CHECK(OFF(kos_audio_status_t, free_frames) == 12);
CHECK(OFF(kos_audio_status_t, played_lo) == 16);
CHECK(OFF(kos_audio_status_t, played_hi) == 20);
CHECK(OFF(kos_audio_status_t, underruns) == 24);
CHECK(OFF(kos_audio_status_t, delay_frames) == 28);
CHECK(OFF(kos_audio_status_t, reserved) == 32);

/* Constants are part of the ABI too: values never change. */
CHECK(KOS_AUDIO_OK == 0 && KOS_AUDIO_E_INVALID == -1 && KOS_AUDIO_E_UNAVAILABLE == -2 &&
      KOS_AUDIO_E_NO_MEMORY == -3 && KOS_AUDIO_E_LIMIT == -4 && KOS_AUDIO_E_HANDLE == -5 &&
      KOS_AUDIO_E_UNSUPPORTED == -6 && KOS_AUDIO_E_TIMEOUT == -7 && KOS_AUDIO_E_STOPPED == -8 &&
      KOS_AUDIO_E_DEVICE == -9);
CHECK(KOS_AUDIO_NO_STREAM == 0u && KOS_AUDIO_DEFAULT_DEVICE == 0u);
CHECK(KOS_AUDIO_FOREVER == 0xFFFFFFFFu);
CHECK(KOS_AUDIO_FORMAT_S16LE == 1u && KOS_AUDIO_FORMAT_BIT(KOS_AUDIO_FORMAT_S16LE) == 2u);
CHECK(KOS_AUDIO_RATE_44100 == 1u && KOS_AUDIO_RATE_48000 == 2u);
CHECK(KOS_AUDIO_DEV_OUTPUT == 1u && KOS_AUDIO_DEV_DEFAULT == 2u);
CHECK(KOS_AUDIO_STATE_STOPPED == 1u && KOS_AUDIO_STATE_PLAYING == 2u &&
      KOS_AUDIO_STATE_DRAINING == 3u && KOS_AUDIO_STATE_ERROR == 4u);
CHECK(KOS_AUDIO_MAX_STREAMS == 4u && KOS_AUDIO_NAME_MAX == 32u && KOS_AUDIO_MAX_CHANNELS == 2u);
CHECK(KOS_AUDIO_BUFFER_MIN == 256u && KOS_AUDIO_BUFFER_MAX == 96000u);
CHECK(KOS_AUDIO_DEVICE_STREAMS == 8u && KOS_AUDIO_VOLUME_UNITY == 0x10000u);

/* The functions keep their signatures (a program built against them calls
   through these exact types). */
static int32_t (*const check_set_volume)(kos_audio_stream_t, uint32_t, uint32_t) = kos_audio_set_volume;
static int32_t (*const check_get_volume)(kos_audio_stream_t, uint32_t*, uint32_t*) = kos_audio_get_volume;
static int32_t (*const check_set_master)(uint32_t, uint32_t, uint32_t) = kos_audio_set_master_volume;
static int32_t (*const check_get_master)(uint32_t, uint32_t*, uint32_t*) = kos_audio_get_master_volume;
void* audio_abi_check_functions[] = {
    (void*)check_set_volume, (void*)check_get_volume, (void*)check_set_master, (void*)check_get_master,
};
