/* The first program built with the x86-64 SDK (#386): a static ELF64 that
 * writes a line and exits with a known code (KOS64_HELLO_CODE), the
 * argument it was given and its own data, rodata and bss checked first. */
#include <kos/libkos64.h>

static const char greeting[] = "hello64: an ELF64 program in Ring 3, argument ";
static unsigned long counter = 7;          /* .data */
static char scratch[256];                  /* .bss: zero */

int main(unsigned long arg) {
    for (unsigned i = 0; i < sizeof scratch; ++i)
        if (scratch[i]) return 1;
    memset(scratch, 'x', sizeof scratch);
    counter += arg;
    kos_puts(greeting);
    kos_put_dec(arg);
    kos_puts(", data ");
    kos_put_dec(counter);
    kos_puts("\n");
    return counter == 7 + arg ? KOS64_HELLO_CODE : 2;
}
