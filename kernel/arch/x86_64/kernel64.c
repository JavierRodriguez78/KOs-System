/* The x86-64 kernel's C entry (#379): links common KOs code (the kernel's
 * string functions) into the ELF64 image, so the profile proves that shared
 * C code builds for both architectures. #380 replaces this with the boot path.
 */
#include <lib/libc/string.h>

static unsigned char kos_x86_64_scratch[64];

void kos_x86_64_main(void) {
    memset(kos_x86_64_scratch, 0, sizeof kos_x86_64_scratch);
}
