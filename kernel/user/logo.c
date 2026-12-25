#include "gfx_demo_runtime.h"
#include "presentation_logo_generated.h"

int main(void) {
    uint16_t cs; __asm__ volatile("movw %%cs,%0":"=r"(cs));
    if((cs&3)!=3)return 2;
    if(kos_argc()!=1){kos_printf("Usage: logo\n");return 1;}
    kos_puts("\n");
    kos_puts(kos_present_logo_text);
    kos_puts("\n");
    return 0;
}
