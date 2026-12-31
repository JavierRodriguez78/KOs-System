/* The built-in Ring 3 image (#385), a flat binary built from selftest64.c
 * (see kernel/cmake/x86_64/CMakeLists.txt). Read-only data of the kernel:
 * each process gets private copies of its pages (process64.cpp). */
    .section .rodata
    .balign 4096
    .global kos64_user_image, kos64_user_image_end
kos64_user_image:
    .incbin "selftest64.bin"
kos64_user_image_end:

    .section .note.GNU-stack, "", @progbits
