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
#   cmake --build build-x86_64 --target efi-image    # UEFI disk image, GPT + ESP (#382)
#   cmake --build build-x86_64 --target uefi-boot-test   # boots it in OVMF
#   cmake --build build-x86_64 --target elf64_tests      # ELF64 checks, built programs too (#386)
#   cmake --build build-x86_64 --target smp64_tests      # ACPI/MADT and the AP start plan (#387)
#   cmake --build build-x86_64 --target drivers64_tests  # PCI, DMA, PS/2, virtio-blk, desktop (#388)
#   cmake --build build-x86_64 --target desktop-test     # drivers and desktop under OVMF (#388)
#   cmake --build build-x86_64 --target heap64_tests     # the kernel heap's allocator (#389)
#   cmake --build build-x86_64 --target files64_tests    # the file service over the real FAT32 driver (#389)
#   cmake --build build-x86_64 --target apps-test        # shell, files, a Ring 3 window under OVMF (#389)
#   cmake --build build-x86_64 --target webserver_tests  # web server engine, host + Ring 3 builds (#614)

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
    ${KOS_SRC_DIR}/drivers/virtio/virtio_pci.cpp
    ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp
)
set(KOS_X64_ARCH_SOURCES
    ${KOS_X64_DIR}/boot/entry.S
    ${KOS_X64_DIR}/boot/traps.S
    ${KOS_X64_DIR}/kernel64.c
    ${KOS_X64_DIR}/boot_info64.cpp
    ${KOS_X64_DIR}/vm64.cpp
    ${KOS_X64_DIR}/interrupts64.cpp
    ${KOS_X64_DIR}/process64.cpp
    ${KOS_X64_DIR}/smp64.cpp
    ${KOS_X64_DIR}/drivers64.cpp
    ${KOS_X64_DIR}/firmware64.cpp
    ${KOS_X64_DIR}/boot/ap_trampoline.S
    ${KOS_X64_DIR}/user/user_image.S
)

# The built-in Ring 3 programs (#385, #386): static ELF64 executables for
# Ring 3 (SSE allowed in the CPU, never used by the compiler:
# -mgeneral-regs-only), linked at 0x400000 by the SDK's sdk/elf64.ld, then
# included as files by user/user_image.S and checked by the loader.
#   selftest64.elf  init and its programs (its own entry point, no crt0)
#   hello64.elf, crash64.elf  SDK programs: sdk/crt0.S + sdk/libkos64.c
#   i386_fixture.elf  an ELF32 the loader must refuse by name
set(KOS_X64_USER_OUT "${KOS_X64_OUT}/user")
set(KOS_X64_SDK_DIR "${KOS_X64_DIR}/user/sdk")
set(KOS_X64_USER_LD "${KOS_X64_SDK_DIR}/elf64.ld")
find_program(KOS_OBJCOPY NAMES objcopy ${CMAKE_OBJCOPY})
set(KOS_X64_USER_CFLAGS -m64 -O2 -std=gnu11 -ffreestanding -fno-builtin -nostdlib -fno-pic -fno-pie
    -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone -mgeneral-regs-only
    -Wall -Wextra -Werror -I${KOS_INCLUDE_DIR})
set(KOS_X64_USER_LDFLAGS -m elf_x86_64 -nostdlib -static --build-id=none -z max-page-size=0x1000
    -z noexecstack -T ${KOS_X64_USER_LD})
set(KOS_X64_USER_HEADERS ${KOS_INCLUDE_DIR}/kos/user_syscall64.h ${KOS_INCLUDE_DIR}/kos/user_image64.h
    ${KOS_INCLUDE_DIR}/kos/libkos64.h ${KOS_INCLUDE_DIR}/kos/user_sdk64.h)
set(KOS_X64_USER_ELFS)

add_custom_command(
    OUTPUT ${KOS_X64_USER_OUT}/selftest64.elf
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_X64_USER_OUT}
    COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_USER_CFLAGS} -c ${KOS_X64_DIR}/user/selftest64.c -o ${KOS_X64_USER_OUT}/selftest64.o
    COMMAND "${CMAKE_LINKER}" ${KOS_X64_USER_LDFLAGS} -e kos64_user_start -o ${KOS_X64_USER_OUT}/selftest64.elf
            ${KOS_X64_USER_OUT}/selftest64.o
    DEPENDS ${KOS_X64_DIR}/user/selftest64.c ${KOS_X64_USER_LD} ${KOS_X64_USER_HEADERS}
    COMMENT "Building the x86-64 Ring 3 self-test (ELF64)"
    VERBATIM)
list(APPEND KOS_X64_USER_ELFS ${KOS_X64_USER_OUT}/selftest64.elf)

# The SDK's objects, shared by every SDK program
add_custom_command(
    OUTPUT ${KOS_X64_USER_OUT}/crt0.o ${KOS_X64_USER_OUT}/libkos64.a
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_X64_USER_OUT}
    COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_USER_CFLAGS} -c ${KOS_X64_SDK_DIR}/crt0.S -o ${KOS_X64_USER_OUT}/crt0.o
    COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_USER_CFLAGS} -c ${KOS_X64_SDK_DIR}/libkos64.c -o ${KOS_X64_USER_OUT}/libkos64.o
    COMMAND "${CMAKE_AR}" rcs ${KOS_X64_USER_OUT}/libkos64.a ${KOS_X64_USER_OUT}/libkos64.o
    DEPENDS ${KOS_X64_SDK_DIR}/crt0.S ${KOS_X64_SDK_DIR}/libkos64.c ${KOS_X64_USER_HEADERS}
    COMMENT "Building the x86-64 Ring 3 SDK (crt0, libkos64)"
    VERBATIM)
add_custom_target(user-sdk64 DEPENDS ${KOS_X64_USER_OUT}/crt0.o ${KOS_X64_USER_OUT}/libkos64.a)
foreach(program hello64 crash64 elf64_hello elf64_fault)
    add_custom_command(
        OUTPUT ${KOS_X64_USER_OUT}/${program}.elf
        COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_USER_CFLAGS} -c ${KOS_X64_DIR}/user/${program}.c -o ${KOS_X64_USER_OUT}/${program}.o
        COMMAND "${CMAKE_LINKER}" ${KOS_X64_USER_LDFLAGS} -o ${KOS_X64_USER_OUT}/${program}.elf
                ${KOS_X64_USER_OUT}/crt0.o ${KOS_X64_USER_OUT}/${program}.o ${KOS_X64_USER_OUT}/libkos64.a
        DEPENDS ${KOS_X64_DIR}/user/${program}.c ${KOS_X64_USER_OUT}/crt0.o ${KOS_X64_USER_OUT}/libkos64.a
                ${KOS_X64_USER_LD} ${KOS_X64_USER_HEADERS}
        COMMENT "Building the x86-64 SDK program ${program} (ELF64)"
        VERBATIM)
    list(APPEND KOS_X64_USER_ELFS ${KOS_X64_USER_OUT}/${program}.elf)
endforeach()

add_custom_command(
    OUTPUT ${KOS_X64_USER_OUT}/i386_fixture.elf
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_X64_USER_OUT}
    COMMAND ${CMAKE_C_COMPILER} -m32 -c ${KOS_X64_DIR}/user/i386_fixture.S -o ${KOS_X64_USER_OUT}/i386_fixture.o
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -nostdlib -static --build-id=none -Ttext=0x400000
            -o ${KOS_X64_USER_OUT}/i386_fixture.elf ${KOS_X64_USER_OUT}/i386_fixture.o
    DEPENDS ${KOS_X64_DIR}/user/i386_fixture.S
    COMMENT "Building an ELF32 i386 file the x86-64 loader must refuse"
    VERBATIM)
list(APPEND KOS_X64_USER_ELFS ${KOS_X64_USER_OUT}/i386_fixture.elf)
# What user/user_image.S includes in the kernel (the session's programs are not)
set(KOS_X64_USER_ELFS_BUILTIN ${KOS_X64_USER_ELFS})

# The session's programs (#389): on the data partition's /bin, started by
# EXEC with argc/argv (sdk/crt0_main.S). The same freestanding runtime the
# i386 Ring 3 demos use (user/gfx_demo_runtime.c, libc stdio and string,
# the 8x8 font), now free of i386 pointer sizes; ls and gfxdemo are the
# i386 programs' own sources, the others new portable sources.
set(KOS_X64_APP_OUT "${KOS_X64_USER_OUT}/apps")
set(KOS_X64_APP_CFLAGS ${KOS_X64_USER_CFLAGS} -Wno-misleading-indentation)
set(KOS_X64_APP_RUNTIME_SRCS
    ${KOS_X64_SDK_DIR}/crt0_main.S
    ${KOS_ROOT_DIR}/user/gfx_demo_runtime.c
    ${KOS_SRC_DIR}/libc/stdio.c
    ${KOS_SRC_DIR}/lib/libc/string.c
    ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp)
add_custom_command(
    OUTPUT ${KOS_X64_APP_OUT}/crt0_main.o ${KOS_X64_APP_OUT}/libapp64.a
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_X64_APP_OUT}
    COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_APP_CFLAGS} -c ${KOS_X64_SDK_DIR}/crt0_main.S -o ${KOS_X64_APP_OUT}/crt0_main.o
    COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_APP_CFLAGS} -c ${KOS_ROOT_DIR}/user/gfx_demo_runtime.c -o ${KOS_X64_APP_OUT}/runtime.o
    COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_APP_CFLAGS} -c ${KOS_SRC_DIR}/libc/stdio.c -o ${KOS_X64_APP_OUT}/stdio.o
    COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_APP_CFLAGS} -c ${KOS_SRC_DIR}/lib/libc/string.c -o ${KOS_X64_APP_OUT}/string.o
    COMMAND ${CMAKE_CXX_COMPILER} -m64 -O2 -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-exceptions -fno-rtti
            -fno-asynchronous-unwind-tables -mno-red-zone -mgeneral-regs-only -I${KOS_INCLUDE_DIR}
            -c ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp -o ${KOS_X64_APP_OUT}/font.o
    COMMAND ${CMAKE_COMMAND} -E rm -f ${KOS_X64_APP_OUT}/libapp64.a
    COMMAND "${CMAKE_AR}" rcs ${KOS_X64_APP_OUT}/libapp64.a ${KOS_X64_APP_OUT}/runtime.o ${KOS_X64_APP_OUT}/stdio.o
            ${KOS_X64_APP_OUT}/string.o ${KOS_X64_APP_OUT}/font.o
    DEPENDS ${KOS_X64_APP_RUNTIME_SRCS} ${KOS_X64_USER_HEADERS} ${KOS_INCLUDE_DIR}/kos/user_syscall.h
            ${KOS_INCLUDE_DIR}/kos/user_media.h ${KOS_INCLUDE_DIR}/kos/gfx.h ${KOS_ROOT_DIR}/user/gfx_demo_runtime.h
    COMMENT "Building the x86-64 session's runtime (crt0_main, gfx_demo_runtime, libc)"
    VERBATIM)
set(KOS_X64_APPS)
foreach(pair "sh:arch/x86_64/user/apps/sh.c" "ls:user/ls.c" "cat:arch/x86_64/user/apps/cat.c"
             "mkdir:arch/x86_64/user/apps/mkdir.c" "rm:arch/x86_64/user/apps/rm.c" "mv:arch/x86_64/user/apps/mv.c"
             "gfxdemo:application/gfxdemo.c")
    string(REPLACE ":" ";" pair "${pair}")
    list(GET pair 0 app)
    list(GET pair 1 src)
    add_custom_command(
        OUTPUT ${KOS_X64_APP_OUT}/${app}.elf
        COMMAND ${CMAKE_C_COMPILER} ${KOS_X64_APP_CFLAGS} -DKOS_RING3_GRAPHICS_DEMO -Dmain=kos_demo_main
                -c ${KOS_ROOT_DIR}/${src} -o ${KOS_X64_APP_OUT}/${app}.o
        COMMAND "${CMAKE_LINKER}" ${KOS_X64_USER_LDFLAGS} -o ${KOS_X64_APP_OUT}/${app}.elf
                ${KOS_X64_APP_OUT}/crt0_main.o ${KOS_X64_APP_OUT}/${app}.o ${KOS_X64_APP_OUT}/libapp64.a
        DEPENDS ${KOS_ROOT_DIR}/${src} ${KOS_X64_APP_OUT}/crt0_main.o ${KOS_X64_APP_OUT}/libapp64.a ${KOS_X64_USER_LD}
                ${KOS_ROOT_DIR}/user/diagnostic_io.h ${KOS_ROOT_DIR}/user/file_diagnostic.h
        COMMENT "Building the x86-64 session program ${app} (ELF64)"
        VERBATIM)
    list(APPEND KOS_X64_APPS ${KOS_X64_APP_OUT}/${app}.elf)
endforeach()

# The data partition's tree: /bin (the programs), /home (a readme), /tmp
set(KOS_X64_DATA_DIR "${KOS_X64_OUT}/data")
set(KOS_X64_DATA_STAMP "${KOS_X64_OUT}/data.stamp")
add_custom_command(
    OUTPUT ${KOS_X64_DATA_STAMP}
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${KOS_X64_DATA_DIR}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_X64_DATA_DIR}/bin ${KOS_X64_DATA_DIR}/home ${KOS_X64_DATA_DIR}/tmp
    COMMAND ${CMAKE_COMMAND} -E copy ${KOS_X64_APPS} ${KOS_X64_DATA_DIR}/bin
    COMMAND ${CMAKE_COMMAND} -E copy ${KOS_X64_DIR}/user/data/home/readme.txt ${KOS_X64_DATA_DIR}/home/readme.txt
    COMMAND ${CMAKE_COMMAND} -E touch ${KOS_X64_DATA_STAMP}
    DEPENDS ${KOS_X64_APPS} ${KOS_X64_DIR}/user/data/home/readme.txt
    COMMENT "Staging the x86-64 data partition's tree"
    VERBATIM)
add_custom_target(apps64 DEPENDS ${KOS_X64_DATA_STAMP})
list(APPEND KOS_X64_USER_ELFS ${KOS_X64_APPS})

add_custom_target(user-elf64-fixtures DEPENDS ${KOS_X64_USER_ELFS})
set_source_files_properties(${KOS_X64_DIR}/user/user_image.S PROPERTIES
    OBJECT_DEPENDS "${KOS_X64_USER_ELFS_BUILTIN}"
    COMPILE_OPTIONS "-Wa,-I,${KOS_X64_USER_OUT}")

add_library(kernel64_objs OBJECT ${KOS_X64_ARCH_SOURCES} ${KOS_X64_COMMON_SOURCES})
target_compile_options(kernel64_objs PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:${KOS_ARCH_C_FLAG_LIST} ${KOS_X64_FREESTANDING} -Wall -Wextra>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti -fno-use-cxa-atexit -fno-threadsafe-statics>
    $<$<COMPILE_LANGUAGE:ASM>:${KOS_ARCH_ASM_FLAGS}>)

# The session (#389): the common FAT32 driver and what it includes by path,
# with the x86-64 stand-ins of arch/x86_64/compat/ first on the include path
# (the i386 TTY, logger, heap, thread manager are not part of this kernel)
add_library(kernel64_fs_objs OBJECT
    ${KOS_SRC_DIR}/fs/fat32.cpp
    ${KOS_SRC_DIR}/lib/string.cpp
    ${KOS_SRC_DIR}/drivers/driver.cpp
    ${KOS_X64_DIR}/compat64.cpp
    ${KOS_X64_DIR}/session64.cpp)
target_include_directories(kernel64_fs_objs BEFORE PRIVATE ${KOS_X64_DIR}/compat ${KOS_X64_DIR})
target_compile_options(kernel64_fs_objs PRIVATE
    ${KOS_ARCH_C_FLAG_LIST} ${KOS_X64_FREESTANDING} -Wall -Wextra
    -fno-exceptions -fno-rtti -fno-use-cxa-atexit -fno-threadsafe-statics)
set_source_files_properties(${KOS_SRC_DIR}/fs/fat32.cpp PROPERTIES COMPILE_OPTIONS "-Wno-unused-but-set-variable")

# The low .boot segment is RWX on purpose: it runs before paging and is not
# mapped afterwards (#383). Silence binutils >= 2.39's warning for it.
execute_process(COMMAND "${CMAKE_LINKER}" --help OUTPUT_VARIABLE KOS_X64_LD_HELP ERROR_QUIET)
set(KOS_X64_LD_NO_RWX_WARNING "")
if(KOS_X64_LD_HELP MATCHES "no-warn-rwx-segments")
    set(KOS_X64_LD_NO_RWX_WARNING --no-warn-rwx-segments)
endif()
set(KOS_X64_KERNEL "${KOS_X64_OUT}/kos-x86_64.elf")
add_custom_command(
    OUTPUT ${KOS_X64_KERNEL}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_X64_OUT}
    COMMAND "${CMAKE_LINKER}" -m ${KOS_ARCH_LD_EMULATION} -z max-page-size=0x1000 --build-id=none -nostdlib ${KOS_X64_LD_NO_RWX_WARNING}
            -T ${KOS_ARCH_LDSCRIPT} -o ${KOS_X64_KERNEL} $<TARGET_OBJECTS:kernel64_objs> $<TARGET_OBJECTS:kernel64_fs_objs>
    DEPENDS kernel64_objs kernel64_fs_objs $<TARGET_OBJECTS:kernel64_objs> $<TARGET_OBJECTS:kernel64_fs_objs>
            ${KOS_ARCH_LDSCRIPT}
    COMMENT "Linking the x86-64 kernel"
    VERBATIM COMMAND_EXPAND_LISTS)
add_custom_target(kernel64 ALL DEPENDS ${KOS_X64_KERNEL})

add_custom_target(check-arch
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/check_elf_arch.py"
            --class ${KOS_ARCH_ELF_CLASS} --machine "${KOS_ARCH_ELF_MACHINE}" ${KOS_X64_KERNEL}
    DEPENDS kernel64 VERBATIM)

# BIOS GRUB test ISO (#380): Multiboot2 into the 32-bit stage of entry.S.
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

# UEFI disk image (#382): GPT with a FAT32 ESP, EFI/BOOT/BOOTX64.EFI = GRUB
# x86_64-efi, which loads the same Multiboot2 kernel and ends Boot Services.
# Reproducible and built without root (tools/x64_efi_image.py).
set(KOS_GRUB_EFI_DIR "/usr/lib/grub/x86_64-efi" CACHE PATH "GRUB x86_64-efi modules (Debian/Ubuntu: grub-efi-amd64-bin)")
set(KOS_X64_EFI_IMG "${KOS_X64_OUT}/kos-x86_64-uefi.img")
configure_file("${KOS_X64_DIR}/boot/grub-efi.cfg" "${KOS_X64_OUT}/grub-efi.cfg" @ONLY)
add_custom_command(
    OUTPUT ${KOS_X64_EFI_IMG}
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/x64_efi_image.py" --kernel ${KOS_X64_KERNEL}
            --grub-dir ${KOS_GRUB_EFI_DIR} --config ${KOS_X64_OUT}/grub-efi.cfg --output ${KOS_X64_EFI_IMG}
            --data-dir ${KOS_X64_DATA_DIR}
    DEPENDS kernel64 ${KOS_X64_KERNEL} ${KOS_X64_OUT}/grub-efi.cfg "${KOS_ROOT_DIR}/../tools/x64_efi_image.py"
            ${KOS_X64_DATA_STAMP}
    COMMENT "Building the x86-64 UEFI disk image (ESP + KOS64DATA)"
    VERBATIM)
add_custom_target(efi-image DEPENDS ${KOS_X64_EFI_IMG})

# OVMF without CSM (Debian/Ubuntu: ovmf). The 4M build first (Ubuntu 24.04),
# then the older 2M names.
find_file(KOS_OVMF_CODE NAMES OVMF_CODE_4M.fd OVMF_CODE.fd PATHS /usr/share/OVMF /usr/share/ovmf /usr/share/edk2/ovmf
          NO_DEFAULT_PATH DOC "OVMF firmware code (no Secure Boot keys)")
find_file(KOS_OVMF_VARS NAMES OVMF_VARS_4M.fd OVMF_VARS.fd PATHS /usr/share/OVMF /usr/share/ovmf /usr/share/edk2/ovmf
          NO_DEFAULT_PATH DOC "OVMF NVRAM template matching KOS_OVMF_CODE")
add_custom_target(uefi-boot-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/x64_uefi_boot_test.py" ${KOS_X64_KERNEL} ${KOS_GRUB_EFI_DIR}
            "${KOS_X64_DIR}/boot/grub-efi.cfg" ${KOS_OVMF_CODE} ${KOS_OVMF_VARS}
    DEPENDS kernel64 USES_TERMINAL VERBATIM)

# The base drivers and the first desktop under OVMF (#388): PCI, virtio-blk
# test disks (only their scratch sector written), PS/2 keyboard and mouse
# through QMP, the GOP desktop checked by screendump
add_custom_target(desktop-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/x64_desktop_test.py" ${KOS_X64_KERNEL} ${KOS_GRUB_EFI_DIR}
            "${KOS_X64_DIR}/boot/grub-efi.cfg" ${KOS_OVMF_CODE} ${KOS_OVMF_VARS}
    DEPENDS kernel64 USES_TERMINAL VERBATIM)

# The session under OVMF (#389): the shell and file commands from the
# image's KOS64DATA partition, a Ring 3 window, the disk checked afterwards
add_custom_target(apps-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/x64_apps_test.py" ${KOS_X64_EFI_IMG} ${KOS_OVMF_CODE} ${KOS_OVMF_VARS}
    DEPENDS efi-image USES_TERMINAL VERBATIM)

# The boot information contract's host tests (#381), shared with i386
add_custom_target(boot_info_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/boot/test_boot_info.cpp -o ${CMAKE_BINARY_DIR}/boot_info_test
    COMMAND ${CMAKE_BINARY_DIR}/boot_info_test
    VERBATIM)

# The virtual memory rules' host tests (#383)
add_custom_target(vm64_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/memory/test_vm64.cpp -o ${CMAKE_BINARY_DIR}/vm64_test
    COMMAND ${CMAKE_BINARY_DIR}/vm64_test
    VERBATIM)

# The interrupt decisions' host tests (#384)
add_custom_target(interrupts64_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/interrupts/test_x64_interrupts.cpp -o ${CMAKE_BINARY_DIR}/interrupts64_test
    COMMAND ${CMAKE_BINARY_DIR}/interrupts64_test
    VERBATIM)

# The ELF64 checks' host tests (#386): built files, every refusal,
# truncation at every length, random corruption; the real built programs too
add_custom_target(elf64_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/process/test_elf64.cpp -o ${CMAKE_BINARY_DIR}/elf64_test
    COMMAND ${CMAKE_BINARY_DIR}/elf64_test ${KOS_X64_USER_ELFS}
    DEPENDS ${KOS_X64_USER_ELFS}
    VERBATIM)

# Transactional mapping tests retained from #640.
add_custom_target(elf64_loader_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/process/test_elf64_loader.cpp -o ${CMAKE_BINARY_DIR}/elf64_loader_test
    COMMAND ${CMAKE_BINARY_DIR}/elf64_loader_test
    VERBATIM)

# The process decisions' host tests (#385): table, Ring 3 frames, user
# copies, the syscall ABI
add_custom_target(process64_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/process/test_x64_process.cpp -o ${CMAKE_BINARY_DIR}/process64_test
    COMMAND ${CMAKE_BINARY_DIR}/process64_test
    VERBATIM)

# The multiprocessor decisions' host tests (#387): ACPI/MADT discovery and
# every refusal, the start plan, the trampoline page, random corruption
add_custom_target(smp64_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/smp/test_x64_smp.cpp -o ${CMAKE_BINARY_DIR}/smp64_test
    COMMAND ${CMAKE_BINARY_DIR}/smp64_test
    VERBATIM)

# The base drivers' host tests (#388): PCI BARs (64-bit, above 4 GiB, never
# probing a display controller), DMA masks, PS/2 streams, virtio-blk and the
# test disk's write rule, the desktop drawn into a pixel buffer
add_custom_target(drivers64_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/drivers/test_x64_drivers.cpp ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp
            -o ${CMAKE_BINARY_DIR}/drivers64_test
    COMMAND ${CMAKE_BINARY_DIR}/drivers64_test
    VERBATIM)

# The web server engine (#614, #628, #615): configuration, routes and handlers,
# engine states and exchanges with fake adapters (host), and the Ring 3
# builds for i386 and x86-64 with no system calls or outside symbols (tools/webserver_build_check.py)
file(GLOB KOS_WEBSERVER_SOURCES CONFIGURE_DEPENDS "${KOS_ROOT_DIR}/user/webserver/*.c")
add_custom_target(webserver_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" cc -std=c11 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_ROOT_DIR}/user/webserver
            ${KOS_ROOT_DIR}/tests/webserver/test_ws_engine.c ${KOS_WEBSERVER_SOURCES}
            -o ${CMAKE_BINARY_DIR}/webserver_engine_test
    COMMAND ${CMAKE_BINARY_DIR}/webserver_engine_test
    # The KOs socket adapter (#615) against a fake kernel
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" cc -std=c11 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR} -I${KOS_ROOT_DIR}/user/webserver
            ${KOS_ROOT_DIR}/tests/webserver/test_ws_kos_net.c ${KOS_ROOT_DIR}/user/webserver/platform/ws_kos_net.c
            -o ${CMAKE_BINARY_DIR}/webserver_kos_net_test
    COMMAND ${CMAKE_BINARY_DIR}/webserver_kos_net_test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" cc -std=c11 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR} -I${KOS_ROOT_DIR}/user/webserver
            ${KOS_ROOT_DIR}/tests/webserver/test_ws_kos_fs.c ${KOS_ROOT_DIR}/user/webserver/platform/ws_kos_fs.c
            ${KOS_ROOT_DIR}/user/webserver/platform/ws_kos_net.c ${KOS_WEBSERVER_SOURCES}
            -o ${CMAKE_BINARY_DIR}/webserver_kos_fs_test
    COMMAND ${CMAKE_BINARY_DIR}/webserver_kos_fs_test
    # HTTP/1.1 parser and responses (#616), fuzz with a fixed seed
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" cc -std=c11 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_ROOT_DIR}/user/webserver
            ${KOS_ROOT_DIR}/tests/webserver/test_ws_http.c ${KOS_WEBSERVER_SOURCES}
            -o ${CMAKE_BINARY_DIR}/webserver_http_test
    COMMAND ${CMAKE_BINARY_DIR}/webserver_http_test
    # The connection service (#618): pool, deadlines, 503, slow and gone clients, stop
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" cc -std=c11 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_ROOT_DIR}/user/webserver
            ${KOS_ROOT_DIR}/tests/webserver/test_ws_server.c ${KOS_WEBSERVER_SOURCES}
            -o ${CMAKE_BINARY_DIR}/webserver_server_test
    COMMAND ${CMAKE_BINARY_DIR}/webserver_server_test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/webserver_build_check.py"
    COMMENT "Building and running the web server engine host tests and build check"
    VERBATIM)

# The kernel heap's allocator (#389): first fit, merging, growth, refused
# frees, 200000 random operations with their contents checked
add_custom_target(heap64_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/memory/test_heap64.cpp -o ${CMAKE_BINARY_DIR}/heap64_test
    COMMAND ${CMAKE_BINARY_DIR}/heap64_test
    VERBATIM)

# The session's file service (#389) over the common FAT32 driver, built with
# the x86-64 compat headers, on a volume made by mkfs.fat and mtools
add_custom_target(files64_tests
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -Wno-unused-but-set-variable -fsanitize=address,undefined -fno-sanitize-recover=all
            -I${KOS_X64_DIR}/compat -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/process/test_x64_files.cpp ${KOS_SRC_DIR}/fs/fat32.cpp ${KOS_SRC_DIR}/lib/string.cpp
            ${KOS_SRC_DIR}/drivers/driver.cpp -o ${CMAKE_BINARY_DIR}/files64_test
    COMMAND ${CMAKE_BINARY_DIR}/files64_test
    VERBATIM)

# Boots the kernel in QEMU x86-64: long mode verified, exceptions diagnosed,
# a CPU without long mode refused, several boots in a row (#380)
add_custom_target(boot-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/x64_boot_test.py" ${KOS_X64_KERNEL}
    DEPENDS kernel64 USES_TERMINAL VERBATIM)

# Targets of the i386 build that x86-64 does not have: a clear message
# instead of "no rule to make target" (kernel/docs/x86_64-apps.md).
add_custom_target(diskimg
    COMMAND ${CMAKE_COMMAND} -E echo "'diskimg' (the i386 FAT32 disk) is not part of the x86_64 profile: its disk is the"
    COMMAND ${CMAKE_COMMAND} -E echo "efi-image target (GPT: ESP + KOS64DATA with /bin, /home, /tmp), see kernel/docs/x86_64-apps.md."
    COMMAND ${CMAKE_COMMAND} -E false
    VERBATIM)
add_custom_target(kcc
    COMMAND ${CMAKE_COMMAND} -E echo "'kcc' emits i386 code only (ELF32, the i386 Ring 3 ABI): it is not built for x86_64."
    COMMAND ${CMAKE_COMMAND} -E echo "An x86-64 backend is a separate target still to do; see kernel/docs/x86_64-apps.md."
    COMMAND ${CMAKE_COMMAND} -E false
    VERBATIM)
