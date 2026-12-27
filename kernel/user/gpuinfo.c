#include "gfx_demo_runtime.h"
#include <kos/gpu_report.h>
#include <kos/user_syscall.h>
static kos_gpu_report_t report;
int main(void) {
    uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));if((cs&3)!=3)return 2;
    if(kos_argc()!=1) {
        kos_printf("Usage: gpuinfo (read-only PCI display and virtio-gpu inventory)\n");
        return 1;
    }
    int32_t result=kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GPU_REPORT),
        (uint32_t)(uintptr_t)&report,sizeof(report),0);
    if(result!=KOS_SC_OK || report.length>=KOS_GPU_DETAILS_CAP || report.details[report.length]) {
        kos_printf("gpuinfo: inventory unavailable\n");return 2;
    }
    kos_gpu_info_t* g=&report.info;
    kos_printf("gpuinfo: state=%s contexts=%u resources=%u resource_kib=%u\n",
       kos_gpu_state_name(g->state),g->contexts,g->resources,g->resource_kib);
    kos_printf("gpuinfo: host=%s (guest cannot verify physical acceleration)\n",
       g->host==KOS_GPU_HOST_SOFTWARE?"software CPU":g->host==KOS_GPU_HOST_REPORTED?"reported renderer":"unknown");
    kos_puts(report.details);
    if(report.truncated)kos_printf("gpuinfo: additional diagnostics truncated\n");
    kos_printf("gpuinfo: inventory complete (Ring 3)\n");
    return 0;
}
