cmake_minimum_required(VERSION 3.16)

project(KOSKernel LANGUAGES C CXX ASM)

option(KOS_INPUT_DEBUG "Enable verbose keyboard/mouse/IRQ input diagnostics" OFF)

# -DKOS_ARCH=i386 (default) or x86_64, one per build directory (#379).
include(kernel/cmake/arch/profile.cmake)
add_subdirectory(${KOS_ARCH_SUBDIR})
