#ifndef KOS_AUDIO_APP_RUNTIME_H
#define KOS_AUDIO_APP_RUNTIME_H

#include <lib/libc/string.h>
#include <kos/audio.h>

int32_t kos_argc(void);
const int8_t* kos_argv(int32_t index);
int kos_printf(const char* fmt, ...);
uint32_t audio_app_uptime(void);
int32_t audio_app_read_at(const int8_t* path, uint32_t offset, uint8_t* bytes,
                          uint32_t len, uint32_t* size);
int audio_app_stop_asked(void);
void audio_app_abort(kos_audio_stream_t s);

#endif
