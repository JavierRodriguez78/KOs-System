/* The files kcc-user (the Ring 3 compiler) carries inside itself: its
   runtime, the <kos/...> headers isolated programs may include and the
   libgfx3d sources compiled with programs that include <kos/gfx3d.h>.
   Paths are relative to kernel/ (assemble with -Wa,-I<kernel dir>); each
   file is followed by a zero byte. kcc.c lists them in g_sysfiles. */
#define KCC_FILE(sym, path) \
    .globl sym##_start, sym##_end; \
    .balign 4; \
    sym##_start: .incbin path; \
    sym##_end: .byte 0

    .section .rodata.kcc_files,"a",@progbits
KCC_FILE(kcc_urt_c, "application/kcc_urt.c")
KCC_FILE(kcc_inc_user_syscall_h, "include/kos/user_syscall.h")
KCC_FILE(kcc_inc_e1000_stats_h, "include/kos/e1000_stats.h")
KCC_FILE(kcc_inc_cpu_sample_h, "include/kos/cpu_sample.h")
KCC_FILE(kcc_inc_hw_inventory_h, "include/kos/hw_inventory.h")
KCC_FILE(kcc_inc_gfx_h, "include/kos/gfx.h")
KCC_FILE(kcc_inc_audio_h, "include/kos/audio.h")
KCC_FILE(kcc_inc_gfx3d_h, "include/kos/gfx3d.h")
KCC_FILE(kcc_g3d_internal_h, "libgfx3d/g3d_internal.h")
KCC_FILE(kcc_g3d_device_h, "libgfx3d/g3d_device.h")
KCC_FILE(kcc_g3d_math_c, "libgfx3d/math.c")
KCC_FILE(kcc_g3d_context_c, "libgfx3d/context.c")
KCC_FILE(kcc_g3d_draw_c, "libgfx3d/draw.c")
KCC_FILE(kcc_g3d_raster_c, "libgfx3d/raster.c")
KCC_FILE(kcc_g3d_backend_c, "libgfx3d/backend.c")
KCC_FILE(kcc_g3d_user_h, "libgfx3d/g3d_user.h")
KCC_FILE(kcc_g3d_user_c, "libgfx3d/user_device.c")
    .section .note.GNU-stack,"",@progbits
