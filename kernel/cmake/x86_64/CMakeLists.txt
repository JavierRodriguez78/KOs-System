# The x86-64 build (#379, tracker #378): its own targets in its own build
# directory. Nothing is written outside ${CMAKE_BINARY_DIR}: the i386 build's
# copies into the source tree (kernel/mykernel.bin, disk/bin, output/,
# disk.img) belong to that profile only.
#
#   cmake -S . -B build-x86_64 -DKOS_ARCH=x86_64
#   cmake --build build-x86_64              # kernel ELF64: build-x86_64/x86_64/kos-x86_64.elf
#   cmake --build build-x86_64 --target check-arch
#   cmake --build build-x86_64 --target iso          # BIOS GRUB test ISO (#380)
#   cmake --build build-x86_64 --target boot-test    # boots it in QEMU x86-64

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
    ${KOS_X64_DIR}/boot/traps.S
    ${KOS_X64_DIR}/kernel64.c
    ${KOS_X64_DIR}/boot_info64.cpp
)

add_library(kernel64_objs OBJECT ${KOS_X64_ARCH_SOURCES} ${KOS_X64_COMMON_SOURCES})
target_compile_options(kernel64_objs PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:${KOS_ARCH_C_FLAG_LIST} ${KOS_X64_FREESTANDING} -Wall -Wextra>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-use-cxa-atexit -fno-threadsafe-statics>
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

# BIOS GRUB test ISO (#380): Multiboot2 into the 32-bit stage of entry.S.
# The UEFI image is #382.
set(KOS_X64_ISO_DIR "${KOS_X64_OUT}/isodir")
set(KOS_X64_ISO "${KOS_X64_OUT}/kos-x86_64-bios.iso")
set(KOS64_CMDLINE "")
configure_file("${KOS_X64_DIR}/boot/grub.cfg" "${KOS_X64_OUT}/grub.cfg" @ONLY)
find_program(KOS_GRUB_MKRESCUE grub-mkrescue)
if(KOS_GRUB_MKRESCUE)
    add_custom_command(
        OUTPUT ${KOS_X64_ISO}
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${KOS_X64_ISO_DIR}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_X64_ISO_DIR}/boot/grub
        COMMAND ${CMAKE_COMMAND} -E copy ${KOS_X64_KERNEL} ${KOS_X64_ISO_DIR}/boot/kos-x86_64.elf
        COMMAND ${CMAKE_COMMAND} -E copy ${KOS_X64_OUT}/grub.cfg ${KOS_X64_ISO_DIR}/boot/grub/grub.cfg
        COMMAND ${KOS_GRUB_MKRESCUE} --output=${KOS_X64_ISO} ${KOS_X64_ISO_DIR}
        DEPENDS kernel64 ${KOS_X64_KERNEL} ${KOS_X64_OUT}/grub.cfg
        COMMENT "Building the x86-64 BIOS test ISO"
        VERBATIM)
    add_custom_target(iso DEPENDS ${KOS_X64_ISO})
else()
    add_custom_target(iso
        COMMAND ${CMAKE_COMMAND} -E echo "grub-mkrescue not found (Debian/Ubuntu: grub-pc-bin xorriso)"
        COMMAND ${CMAKE_COMMAND} -E false VERBATIM)
endif()

# The boot information contract's host tests (#381), shared with i386
add_custom_target(boot_info_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/boot/test_boot_info.cpp -o ${CMAKE_BINARY_DIR}/boot_info_test
    COMMAND ${CMAKE_BINARY_DIR}/boot_info_test
    VERBATIM)

# Boots the kernel in QEMU x86-64: long mode verified, exceptions diagnosed,
# a CPU without long mode refused, several boots in a row (#380)
add_custom_target(boot-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/x64_boot_test.py" ${KOS_X64_KERNEL}
    DEPENDS kernel64 USES_TERMINAL VERBATIM)

# Targets of the i386 build that x86-64 does not have yet: a clear message
# instead of "no rule to make target".
foreach(pair "diskimg:#389 (base applications)" "kcc:#389 (SDK and KCC)")
    string(REPLACE ":" ";" pair "${pair}")
    list(GET pair 0 name)
    list(GET pair 1 issue)
    add_custom_target(${name}
        COMMAND ${CMAKE_COMMAND} -E echo "'${name}' is not part of the x86_64 profile yet: see ${issue}."
        COMMAND ${CMAKE_COMMAND} -E false
        VERBATIM)
endforeach()
