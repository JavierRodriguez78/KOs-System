# The i386 profile: the KOs-System that exists today (#379). Its targets,
# images and output locations are those of kernel/cmake/CMakeLists.txt.
set(KOS_ARCH_C_FLAGS "-m32 -march=i386 -mno-sse -mno-mmx -mno-sse2")
set(KOS_ARCH_ASM_FLAGS "-m32")
set(KOS_ARCH_LD_EMULATION "elf_i386")
set(KOS_ARCH_LDSCRIPT "${CMAKE_CURRENT_LIST_DIR}/../../linker.ld")
set(KOS_ARCH_POINTER_SIZE 4)
set(KOS_ARCH_ELF_CLASS "ELF32")
set(KOS_ARCH_ELF_MACHINE "Intel 80386")
set(KOS_ARCH_SUBDIR "kernel/cmake")
set(KOS_ARCH_TOOLCHAIN_HINT
    "On a 64-bit host install the 32-bit multilib, for example on Debian/Ubuntu:\n"
    "  sudo apt-get install gcc-multilib g++-multilib binutils")
