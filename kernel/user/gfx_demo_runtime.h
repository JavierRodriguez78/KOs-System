#ifndef KOS_GFX_DEMO_RUNTIME_H
#define KOS_GFX_DEMO_RUNTIME_H
#include <lib/libc/stdint.h>
#include <lib/libc/stddef.h>
#include <lib/libc/string.h>
int32_t kos_argc(void);
const int8_t* kos_argv(int32_t i);
void kos_puts(const int8_t* text);
int kos_printf(const char* fmt, ...);
int snprintf(char* text, size_t cap, const char* fmt, ...);
uint32_t kos_uptime_ms(void);
uint32_t kos_uptime_us(void);
void kos_sleep_ms(uint32_t ms);
int32_t kos_writefile(const int8_t* path, const uint8_t* data, uint32_t len, uint32_t append);
#endif
