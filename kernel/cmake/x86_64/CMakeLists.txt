# The x86-64 build (#379, tracker #378): its own targets in its own build
# directory. Nothing is written outside ${CMAKE_BINARY_DIR}: the i386 build's
# copies into the source tree (kernel/mykernel.bin, disk/bin, output/,
# disk.img) belong to that profile only.
#
#   cmake -S . -B build-x86_64 -DKOS_ARCH=x86_64
#   cmake --build build-x86_64              # kernel ELF64: build-x86_64/x86_64/kos-x86_64.elf
#   cmake --build build-x86_64 --target check-arch

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
enable_language(ASM)

set(KOS_ROOT_DIR "${CMAKE_CURRENT_LIST_DIR}/../..")
set(KOS_SRC_DIR "${KOS_ROOT_DIR}/src")
set(KOS_INCLUDE_DIR "${KOS_ROOT_DIR}/include")
set(KOS_X64_DIR "${KOS_ROOT_DIR}/arch/x86_64")
set(KOS_X64_OUT "${CMAKE_BINARY_DIR}/x86_64")

include_directories(${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR})

separate_arguments(KOS_ARCH_C_FLAG_LIST UNIX_COMMAND "${KOS_ARCH_C_FLAGS}")
set(KOS_X64_FREESTANDING -ffreestanding -nostdlib -fno-builtin -fno-stack-protector -fno-asynchronous-unwind-tables)

# Common code shared with i386: start with the kernel's string functions;
# each later step (#380-#389) adds what it ports.
set(KOS_X64_COMMON_SOURCES
    ${KOS_SRC_DIR}/lib/libc/string.c
)
set(KOS_X64_ARCH_SOURCES
    ${KOS_X64_DIR}/boot/entry.S
    ${KOS_X64_DIR}/kernel64.c
)

add_library(kernel64_objs OBJECT ${KOS_X64_ARCH_SOURCES} ${KOS_X64_COMMON_SOURCES})
target_compile_options(kernel64_objs PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:${KOS_ARCH_C_FLAG_LIST} ${KOS_X64_FREESTANDING} -Wall -Wextra>
    $<$<COMPILE_LANGUAGE:ASM>:${KOS_ARCH_ASM_FLAGS}>)

set(KOS_X64_KERNEL "${KOS_X64_OUT}/kos-x86_64.elf")
add_custom_command(
    OUTPUT ${KOS_X64_KERNEL}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_X64_OUT}
    COMMAND "${CMAKE_LINKER}" -m ${KOS_ARCH_LD_EMULATION} -z max-page-size=0x1000 --build-id=none -nostdlib
            -T ${KOS_ARCH_LDSCRIPT} -o ${KOS_X64_KERNEL} $<TARGET_OBJECTS:kernel64_objs>
    DEPENDS kernel64_objs $<TARGET_OBJECTS:kernel64_objs> ${KOS_ARCH_LDSCRIPT}
    COMMENT "Linking the x86-64 kernel"
    VERBATIM COMMAND_EXPAND_LISTS)
add_custom_target(kernel64 ALL DEPENDS ${KOS_X64_KERNEL})

add_custom_target(check-arch
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/check_elf_arch.py"
            --class ${KOS_ARCH_ELF_CLASS} --machine "${KOS_ARCH_ELF_MACHINE}" ${KOS_X64_KERNEL}
    DEPENDS kernel64 VERBATIM)

# Targets of the i386 build that x86-64 does not have yet: a clear message
# instead of "no rule to make target".
foreach(pair "iso:#382 (EFI image) and #380 (boot path)" "diskimg:#389 (base applications)"
             "kcc:#389 (SDK and KCC)")
    string(REPLACE ":" ";" pair "${pair}")
    list(GET pair 0 name)
    list(GET pair 1 issue)
    add_custom_target(${name}
        COMMAND ${CMAKE_COMMAND} -E echo "'${name}' is not part of the x86_64 profile yet: see ${issue}."
        COMMAND ${CMAKE_COMMAND} -E false
        VERBATIM)
endforeach()
