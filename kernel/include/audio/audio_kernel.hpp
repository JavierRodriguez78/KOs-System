#pragma once

// Kernel side of the audio service (#34, #35): the instance behind <kos/audio.h>,
// its "audiod" thread and the functions the syscall table points to.

#include <kos/audio.h>

namespace kos { namespace audio {

// Start the audiod thread when there is an audio output. Call once
// multitasking runs. Without a device the API still answers (0 devices).
void StartService();

// A program (address space `pd`) ended: close the streams it left open.
void ProcessExit(uint32_t pd);

// For hardware panels (System Hardware): the service's state. Never waits.
struct Summary {
    bool     running;           // the audiod thread runs (there is an output)
    uint32_t streams;           // streams open, all processes
    uint32_t master_volume;     // 0..KOS_AUDIO_VOLUME_UNITY
    bool     master_muted;
};
Summary GetSummary();

// The syscall table entries, one per <kos/audio.h> function
namespace api {
int32_t DeviceCount();
int32_t DeviceInfo(uint32_t index, kos_audio_device_info_t* out);
int32_t Open(const kos_audio_stream_desc_t* desc, kos_audio_stream_t* out);
int32_t StreamInfo(kos_audio_stream_t s, kos_audio_stream_info_t* out);
int32_t Write(kos_audio_stream_t s, const void* data, uint32_t frames, uint32_t timeout_ms);
int32_t Status(kos_audio_stream_t s, kos_audio_status_t* out);
int32_t Wait(kos_audio_stream_t s, uint32_t min_free, uint32_t timeout_ms);
int32_t Drain(kos_audio_stream_t s, uint32_t timeout_ms);
int32_t Stop(kos_audio_stream_t s);
int32_t Close(kos_audio_stream_t s);
int32_t CloseDeferred(kos_audio_stream_t s);
bool PlaybackAvailable();
int32_t SetVolume(kos_audio_stream_t s, uint32_t volume, uint32_t muted);
int32_t GetVolume(kos_audio_stream_t s, uint32_t* volume, uint32_t* muted);
int32_t SetMasterVolume(uint32_t device, uint32_t volume, uint32_t muted);
int32_t GetMasterVolume(uint32_t device, uint32_t* volume, uint32_t* muted);
}

}} // namespace
