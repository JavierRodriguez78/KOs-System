# The x86-64 profile (#379, tracker #378). Kernel code model: -mcmodel=kernel
# needs the kernel in the top 2 GiB; until the higher-half layout of #380 and
# #383 it is linked low, so the small model is used. No red zone (interrupts
# would overwrite it) and no SSE/MMX in the kernel, as on i386.
set(KOS_ARCH_C_FLAGS "-m64 -march=x86-64 -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-80387 -fno-pic -fno-pie")
set(KOS_ARCH_ASM_FLAGS "-m64")
set(KOS_ARCH_LD_EMULATION "elf_x86_64")
set(KOS_ARCH_LDSCRIPT "${CMAKE_CURRENT_LIST_DIR}/../../arch/x86_64/linker.ld")
set(KOS_ARCH_POINTER_SIZE 8)
set(KOS_ARCH_ELF_CLASS "ELF64")
set(KOS_ARCH_ELF_MACHINE "Advanced Micro Devices X86-64")
set(KOS_ARCH_SUBDIR "kernel/cmake/x86_64")
set(KOS_ARCH_TOOLCHAIN_HINT
    "A host GCC and GNU binutils for x86-64 build it (Debian/Ubuntu: sudo apt-get install build-essential).\n"
    "A cross compiler works too: -DCMAKE_C_COMPILER=x86_64-elf-gcc -DCMAKE_CXX_COMPILER=x86_64-elf-g++ "
    "-DCMAKE_LINKER=x86_64-elf-ld")
