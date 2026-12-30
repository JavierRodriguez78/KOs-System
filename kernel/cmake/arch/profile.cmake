# Architecture profiles (#379).
#
# One build directory builds one architecture, chosen with -DKOS_ARCH=...
# (default i386). The profile file kernel/cmake/arch/<arch>.cmake sets:
#
#   KOS_ARCH_C_FLAGS        compiler flags for kernel C/C++ (the CPU part only)
#   KOS_ARCH_ASM_FLAGS      flags for the assembler driver
#   KOS_ARCH_LD_EMULATION   GNU ld emulation (ld -m ...)
#   KOS_ARCH_LDSCRIPT       the kernel's linker script
#   KOS_ARCH_ELF_CLASS      readelf's "Class:" for the kernel (ELF32/ELF64)
#   KOS_ARCH_ELF_MACHINE    readelf's "Machine:" for the kernel
#   KOS_ARCH_SUBDIR         the CMake directory with the targets of this profile
#
# Then the toolchain is checked here, before any target exists, so a
# missing multilib or linker emulation is one clear message rather than a
# compiler error deep in the build.

set(KOS_ARCHES i386 x86_64)
set(KOS_ARCH "i386" CACHE STRING "Target architecture of this build directory: i386 or x86_64")
set_property(CACHE KOS_ARCH PROPERTY STRINGS ${KOS_ARCHES})
if(NOT KOS_ARCH IN_LIST KOS_ARCHES)
    message(FATAL_ERROR "KOS_ARCH=${KOS_ARCH} is not a known architecture (known: ${KOS_ARCHES})")
endif()

# A build directory keeps the architecture it was first configured for:
# object files, images and ccache namespaces of two architectures must not
# mix. Use another directory (cmake -B build-x86_64 -DKOS_ARCH=x86_64).
if(DEFINED CACHE{KOS_ARCH_CONFIGURED} AND NOT KOS_ARCH_CONFIGURED STREQUAL KOS_ARCH)
    message(FATAL_ERROR
        "${CMAKE_BINARY_DIR} was configured for ${KOS_ARCH_CONFIGURED}, not ${KOS_ARCH}.\n"
        "Each architecture needs its own build directory, for example:\n"
        "  cmake -S . -B build-${KOS_ARCH} -DKOS_ARCH=${KOS_ARCH}\n"
        "To keep using this directory: cmake ${CMAKE_BINARY_DIR} -DKOS_ARCH=${KOS_ARCH_CONFIGURED}")
endif()
set(KOS_ARCH_CONFIGURED "${KOS_ARCH}" CACHE INTERNAL "Architecture this build directory was configured for")

include("${CMAKE_CURRENT_LIST_DIR}/${KOS_ARCH}.cmake")
get_filename_component(KOS_ARCH_LDSCRIPT "${KOS_ARCH_LDSCRIPT}" ABSOLUTE)

# ---- toolchain check

include(CheckCSourceCompiles)
function(kos_check_toolchain)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)   # freestanding: compile only, no host libc link
    set(CMAKE_REQUIRED_FLAGS "${KOS_ARCH_C_FLAGS} -ffreestanding -nostdlib")
    set(CMAKE_REQUIRED_QUIET ON)
    check_c_source_compiles("
        #if defined(__x86_64__)
        #define KOS_GOT x86_64
        #elif defined(__i386__)
        #define KOS_GOT i386
        #endif
        #ifndef KOS_GOT
        #error no x86 target
        #endif
        typedef char kos_ptr_size[sizeof(void*) == ${KOS_ARCH_POINTER_SIZE} ? 1 : -1];
        int kos_probe(void) { return 0; }" KOS_TOOLCHAIN_${KOS_ARCH}_CC)
    if(NOT KOS_TOOLCHAIN_${KOS_ARCH}_CC)
        message(FATAL_ERROR
            "The C compiler (${CMAKE_C_COMPILER}) cannot build ${KOS_ARCH} code with:\n"
            "  ${KOS_ARCH_C_FLAGS}\n${KOS_ARCH_TOOLCHAIN_HINT}")
    endif()
    execute_process(COMMAND "${CMAKE_LINKER}" -V OUTPUT_VARIABLE ld_out ERROR_VARIABLE ld_err RESULT_VARIABLE ld_rc)
    if(NOT ld_rc EQUAL 0 OR NOT ld_out MATCHES "[ \t\n]${KOS_ARCH_LD_EMULATION}[ \t\r\n]")
        message(FATAL_ERROR
            "The linker (${CMAKE_LINKER}) has no '${KOS_ARCH_LD_EMULATION}' emulation, needed for ${KOS_ARCH}.\n"
            "${KOS_ARCH_TOOLCHAIN_HINT}")
    endif()
    find_program(KOS_READELF NAMES readelf)
    if(NOT KOS_READELF)
        message(WARNING "readelf not found: the check-arch target will read the ELF headers itself")
    endif()
endfunction()
kos_check_toolchain()
message(STATUS "KOs architecture: ${KOS_ARCH} (${KOS_ARCH_ELF_CLASS}, ${KOS_ARCH_ELF_MACHINE})")
