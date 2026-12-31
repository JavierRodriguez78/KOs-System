/* A program built with the x86-64 SDK (#386) that faults on purpose: it
 * writes a line, then reads page 0. The kernel must end only this process
 * (#PF, CR2 0) and go on with the others. */
#include <kos/libkos64.h>

int main(unsigned long arg) {
    (void)arg;
    kos_puts("crash64: reading page 0 now\n");
    unsigned long address = 0;
    __asm__ volatile("" : "+r"(address));    /* opaque: a real load, not a trap the compiler puts in */
    return (int)*(volatile unsigned long*)address;
}
