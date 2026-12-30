/* COM1 diagnostic console of the x86-64 kernel (#380). The 32-bit boot
 * stage has already programmed the UART (115200 8N1); this only writes. */
#ifndef KOS_ARCH_X86_64_SERIAL64_H
#define KOS_ARCH_X86_64_SERIAL64_H

#include <stdint.h>

static inline void kos64_outb(uint16_t port, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port)); }
static inline uint8_t kos64_inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

void kos64_putc(char c);
void kos64_puts(const char* s);
void kos64_put_hex(uint64_t v);
void kos64_put_dec(uint64_t v);

#endif
