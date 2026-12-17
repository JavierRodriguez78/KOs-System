# Basic language standards
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD_REQUIRED ON)

enable_language(ASM)

# Set source directory variables
set (KOS_ROOT_DIR "${CMAKE_CURRENT_LIST_DIR}/..")
set (KOS_SRC_DIR "${KOS_ROOT_DIR}/src")
set (KOS_INCLUDE_DIR "${KOS_ROOT_DIR}/include")

# Includes
include_directories(
    ${KOS_INCLUDE_DIR}
    ${KOS_ROOT_DIR} # Allow includes like <arch/x86/...>
)

# Global compile flags mirroring the Makefile
set(COMMON_32_FLAGS "-m32 -march=i386 -mno-sse -mno-mmx -mno-sse2")
set(COMMON_NOSTDLIB_FLAGS "-nostdlib -ffreestanding -fno-builtin -fno-stack-protector")
set(CXX_NO_CXXRTTI_EXC "-fno-rtti -fno-exceptions -fno-use-cxa-atexit -fno-leading-underscore -Wno-write-strings")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${COMMON_32_FLAGS} ${COMMON_NOSTDLIB_FLAGS}")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${COMMON_32_FLAGS} ${COMMON_NOSTDLIB_FLAGS} ${CXX_NO_CXXRTTI_EXC}")
# Use -m32 (not --32) so gcc/cc assembles 32-bit
set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -m32")

# Kernel sources
set(KERNEL_ASM_SOURCES
    ${KOS_SRC_DIR}/loader.s
    ${KOS_ROOT_DIR}/arch/x86/hardware/interrupts/interruptstubs.s
    ${KOS_ROOT_DIR}/arch/x86/hardware/cpu/ap_trampoline.s
)

file(GLOB_RECURSE KERNEL_CPP_SOURCES
    ${KOS_SRC_DIR}/*.cpp
)

# Ensure libc is C-only: exclude any stray C++ sources under src/lib/libc
list(REMOVE_ITEM KERNEL_CPP_SOURCES
    ${KOS_SRC_DIR}/lib/libc/string.cpp
    ${KOS_SRC_DIR}/lib/libc/stdint.cpp
)

# Exclude app-only C-ABI journaling shim from kernel (kernel provides its own C symbol)
list(REMOVE_ITEM KERNEL_CPP_SOURCES
    ${KOS_SRC_DIR}/console/log_to_journal_c.cpp
)

# Exclude app-only syscall stubs from kernel (kernel has its own syscall implementations)
list(REMOVE_ITEM KERNEL_CPP_SOURCES
    ${KOS_SRC_DIR}/lib/syscall_app_stubs.cpp
    ${KOS_SRC_DIR}/lib/syscall_stubs.cpp
)

# Exclude future app/service system files that require stdlib (not yet integrated)
list(REMOVE_ITEM KERNEL_CPP_SOURCES
    ${KOS_SRC_DIR}/services/desktop_entry.cpp
    ${KOS_SRC_DIR}/services/message_queue.cpp
)

# Arch-specific sources (not under src/)
set(ARCH_X86_SOURCES
    ${KOS_ROOT_DIR}/arch/x86/hardware/interrupts/interrupt_manager.cpp
    ${KOS_ROOT_DIR}/arch/x86/hardware/interrupts/interrupt_handler.cpp
    ${KOS_ROOT_DIR}/arch/x86/hardware/pci/peripheral_component_intercontroller.cpp
    ${KOS_ROOT_DIR}/arch/x86/hardware/pci/peripheral_component_inter_connect_device_descriptor.cpp
    # x86 I/O port access implementations (required by many drivers)
    ${KOS_ROOT_DIR}/arch/x86/hardware/port/port.cpp
    ${KOS_ROOT_DIR}/arch/x86/hardware/port/port8bit.cpp
    ${KOS_ROOT_DIR}/arch/x86/hardware/port/port8bitslow.cpp
    ${KOS_ROOT_DIR}/arch/x86/hardware/port/port16bit.cpp
    ${KOS_ROOT_DIR}/arch/x86/hardware/port/port32bit.cpp
    # CMOS Real-Time Clock implementation (needed by logger/time_service)
    ${KOS_ROOT_DIR}/arch/x86/hardware/rtc/rtc.cpp
    # x86 GDT implementation (memory management)
    ${KOS_ROOT_DIR}/arch/x86/memory/gdt.cpp
    # Multiprocessor start-up (ACPI MADT, local APIC, APs)
    ${KOS_ROOT_DIR}/arch/x86/hardware/cpu/smp.cpp
)

# Exclude deprecated demos and commands
list(REMOVE_ITEM KERNEL_CPP_SOURCES
    ${KOS_SRC_DIR}/process/pipe_demo.cpp
    ${KOS_SRC_DIR}/process/scheduler_demo.cpp
)

# Exclude deprecated/disabled service API stub (real implementation lives in service_manager.cpp)
list(REMOVE_ITEM KERNEL_CPP_SOURCES
    ${KOS_SRC_DIR}/services/service_api_stub.cpp
)

# Build kernel objects into an OBJECT library
add_library(kernel_objs OBJECT
    ${KERNEL_CPP_SOURCES}
    ${KERNEL_ASM_SOURCES}
    ${ARCH_X86_SOURCES}
    ${KOS_ROOT_DIR}/src/lib/libc/string.c
    ${KOS_ROOT_DIR}/src/libc/stdio.c
)
target_compile_options(kernel_objs PRIVATE -m32 -march=i386 -mno-sse -mno-mmx -mno-sse2)
target_compile_definitions(kernel_objs PRIVATE KOS_INPUT_DEBUG=$<IF:$<BOOL:${KOS_INPUT_DEBUG}>,1,0>)
option(KOS_VFAT_READ_TEST "Enable the VFAT QEMU read-only fixture probe" OFF)
if(KOS_VFAT_READ_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_VFAT_READ_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
endif()
target_include_directories(kernel_objs PRIVATE ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR})

# Link kernel using ld and the provided linker script
set(KERNEL_BIN ${CMAKE_BINARY_DIR}/mykernel.bin)

add_custom_command(
    OUTPUT ${KERNEL_BIN}
    # libgfx3d is linked in too: the syscall table offers it to programs that
    # cannot link it themselves (kcc programs)
    COMMAND ld -melf_i386 -T ${KOS_ROOT_DIR}/linker.ld -o ${KERNEL_BIN} $<TARGET_OBJECTS:kernel_objs> $<TARGET_OBJECTS:gfx3d>
    # Depend on the object files themselves (not only the target) so the
    # kernel is relinked whenever any source file is recompiled.
    DEPENDS kernel_objs $<TARGET_OBJECTS:kernel_objs> gfx3d $<TARGET_OBJECTS:gfx3d> ${KOS_ROOT_DIR}/linker.ld
    VERBATIM
    COMMAND_EXPAND_LISTS
)

add_custom_target(kernel_bin ALL DEPENDS ${KERNEL_BIN})

# Also drop a copy next to sources for convenience
add_custom_command(TARGET kernel_bin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${KERNEL_BIN} ${KOS_ROOT_DIR}/mykernel.bin
)

# -----------------------
# Applications (.elf) build
# -----------------------

# Minimal support objects that apps link against
add_library(app_support_objs OBJECT
    ${KOS_ROOT_DIR}/src/console/tty.cpp
    ${KOS_ROOT_DIR}/src/console/log_to_journal.cpp
    ${KOS_ROOT_DIR}/src/console/log_to_journal_c.cpp
    ${KOS_ROOT_DIR}/src/console/kcursers_c.cpp
    ${KOS_ROOT_DIR}/src/lib/socket.cpp
    ${KOS_ROOT_DIR}/src/lib/string.cpp
    ${KOS_ROOT_DIR}/src/lib/libc/string.c
    ${KOS_ROOT_DIR}/src/drivers/vga/vga.cpp
    ${KOS_ROOT_DIR}/src/libc/stdio.c
    ${KOS_ROOT_DIR}/src/libc/tokenize.c
    ${KOS_ROOT_DIR}/src/graphics/font8x8_basic.cpp
    ${KOS_ROOT_DIR}/arch/x86/hardware/cpu/cpu.cpp
    ${KOS_ROOT_DIR}/src/lib/syscall_app_stubs.cpp
)
target_include_directories(app_support_objs PRIVATE ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR})
target_compile_options(app_support_objs PRIVATE -m32 -march=i386 -mno-sse -mno-mmx -mno-sse2)
target_compile_definitions(app_support_objs PRIVATE KOS_BUILD_APPS=1)

# Compile-time check of the public graphics ABI (<kos/gfx.h>) on i386.
# Compiled only: a layout change in the header fails the build.
add_library(gfx_abi_check OBJECT ${KOS_ROOT_DIR}/tests/gfx_abi_check.c)
target_include_directories(gfx_abi_check PRIVATE ${KOS_INCLUDE_DIR})
target_compile_options(gfx_abi_check PRIVATE -std=c11 -Wall -Wextra -Werror)
# Minimal 3D renderer example (<kos/gfx3d.h>), compiled only: keeps the
# header usable from C with the applications' flags.
add_library(gfx3d_example OBJECT ${KOS_ROOT_DIR}/tests/gfx3d_example.c)
target_include_directories(gfx3d_example PRIVATE ${KOS_INCLUDE_DIR})
target_compile_options(gfx3d_example PRIVATE -std=c11 -Wall -Wextra -Werror)
# Audio ABI (<kos/audio.h>): layout checks and a minimal program, compiled
# only (the service behind it comes later; see kernel/docs/audio_api.md).
add_library(audio_abi_check OBJECT ${KOS_ROOT_DIR}/tests/audio_abi_check.c
                                   ${KOS_ROOT_DIR}/tests/audio_example.c)
target_include_directories(audio_abi_check PRIVATE ${KOS_INCLUDE_DIR})
target_compile_options(audio_abi_check PRIVATE -std=c11 -Wall -Wextra -Werror)

# libgfx3d: the CPU 3D renderer programs link with (kernel/docs/gfx3d.md);
# add_app(NAME GFX3D) links it into a program. Built with the applications'
# flags; it must be self-contained (programs have no libgcc, libc or
# memcpy), which gfx3d_tests checks first.
set(GFX3D_SOURCES
    ${KOS_ROOT_DIR}/libgfx3d/raster.c
    ${KOS_ROOT_DIR}/libgfx3d/context.c
    ${KOS_ROOT_DIR}/libgfx3d/math.c
    ${KOS_ROOT_DIR}/libgfx3d/draw.c
    ${KOS_ROOT_DIR}/libgfx3d/backend.c
)
add_library(gfx3d OBJECT ${GFX3D_SOURCES})
target_include_directories(gfx3d PRIVATE ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/libgfx3d)
target_compile_options(gfx3d PRIVATE -std=c11 -O2 -Wall -Wextra -Werror
    -m32 -march=i386 -mno-sse -mno-mmx -mno-sse2 -ffreestanding -fno-builtin -fno-stack-protector)

# Ogg Vorbis decoder of playogg (#38): stb_vorbis (public domain, unmodified)
# behind application/ogg/vorbis_dec.c. Built without the host's libc: the
# shim headers give it memcpy & co. (KOs's libc), x87 math and a heapsort.
# Floating point is safe in programs since #84 (the FPU is saved per thread).
add_library(vorbis_dec OBJECT ${KOS_ROOT_DIR}/application/ogg/vorbis_dec.c)
target_compile_definitions(vorbis_dec PRIVATE KOS_OGG_SHIM=1)
target_compile_options(vorbis_dec PRIVATE -std=c11 -O2 -nostdinc
    -I${KOS_ROOT_DIR}/application/ogg/shim
    -m32 -march=i386 -mno-sse -mno-mmx -mno-sse2 -ffreestanding -fno-builtin -fno-stack-protector
    -fno-pic -w)

# Its tests run on the build machine, no QEMU, with the address and
# undefined-behaviour sanitizers (a division by zero or an overflow fails):
#   cmake --build <build> --target gfx3d_tests
# G3D_TEST_PPM=<dir> in the environment also writes the test images.
set(GFX3D_TEST_FLAGS -std=c11 -O1 -g -Wall -Wextra -Werror
    -fsanitize=address,undefined -fno-sanitize-recover=all
    -I${KOS_ROOT_DIR}/tests/gfx3d/host -I${KOS_INCLUDE_DIR} -I${KOS_ROOT_DIR}/libgfx3d)
# Host tests of the HDA controller reset against a simulated controller:
#   cmake --build <build> --target hda_tests
set(HDA_TEST_FLAGS -std=c++17 -O1 -g -Wall -Wextra -Werror
    -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_INCLUDE_DIR})
# Host tests of the PCM service behind <kos/audio.h> (#34). The public header
# brings the OS's own <lib/libc/stdint.h>; on the host the system one is used.
set(AUDIO_TEST_FLAGS -std=c++17 -O1 -g -Wall -Wextra -Werror
    -fsanitize=address,undefined -fno-sanitize-recover=all
    -DLIBC__STDINT_H -include stdint.h -I${KOS_INCLUDE_DIR})
add_custom_target(audio_tests
    COMMAND c++ ${AUDIO_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/audio/test_audio_service.cpp
            ${KOS_ROOT_DIR}/src/audio/audio_service.cpp -o ${CMAKE_BINARY_DIR}/audio_test_service
    COMMAND ${CMAKE_BINARY_DIR}/audio_test_service
    COMMENT "Building and running the audio service host tests"
    VERBATIM)
# The WAV parser of playwav (#37): files built in memory, truncated and damaged
add_custom_target(wav_tests
    COMMAND cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            ${KOS_ROOT_DIR}/tests/wav/test_wav_parse.c -o ${CMAKE_BINARY_DIR}/wav_test_parse
    COMMAND ${CMAKE_BINARY_DIR}/wav_test_parse
    COMMENT "Building and running the WAV parser host tests"
    VERBATIM)
# The Ogg Vorbis decoder of playogg (#38): the test tune decoded page by page
# against stb_vorbis on the whole file, cut and damaged files, x87 math
add_custom_target(ogg_tests
    COMMAND cc -std=c11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -w
            ${KOS_ROOT_DIR}/tests/ogg/test_vorbis_dec.c -lm -o ${CMAKE_BINARY_DIR}/ogg_test_decoder
    COMMAND ${CMAKE_BINARY_DIR}/ogg_test_decoder ${KOS_ROOT_DIR}/../disk/usr/share/sounds/faro.ogg 1152000
            ${KOS_ROOT_DIR}/tests/ogg/short.ogg 96000
    COMMENT "Building and running the Ogg Vorbis decoder host tests"
    VERBATIM)
# The VirtIO PCI transport and split virtqueues (#45), the VirGL probe (#46),
# VirGL resources, transfers and fences (#47), drawing (#48, #49): simulated devices
add_custom_target(virtio_tests
    COMMAND c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virtio_pci.cpp
            ${KOS_ROOT_DIR}/src/drivers/virtio/virtio_pci.cpp -o ${CMAKE_BINARY_DIR}/virtio_test_pci
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_pci
    COMMAND c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_probe.cpp -o ${CMAKE_BINARY_DIR}/virtio_test_virgl
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl
    COMMAND c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl_resources.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_resources
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_resources
    COMMAND c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl_draw.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_draw.cpp
            -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_draw
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_draw
    COMMENT "Building and running the VirtIO transport and VirGL host tests"
    VERBATIM)
add_custom_target(hda_tests
    COMMAND c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hda/test_hda_reset.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_controller.cpp -o ${CMAKE_BINARY_DIR}/hda_test_reset
    COMMAND ${CMAKE_BINARY_DIR}/hda_test_reset
    COMMAND c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hda/test_hda_codec.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_controller.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_command.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_codec.cpp -o ${CMAKE_BINARY_DIR}/hda_test_codec
    COMMAND ${CMAKE_BINARY_DIR}/hda_test_codec
    COMMAND c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hda/test_hda_path.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_controller.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_command.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_codec.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_path.cpp -o ${CMAKE_BINARY_DIR}/hda_test_path
    COMMAND ${CMAKE_BINARY_DIR}/hda_test_path
    COMMAND c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hda/test_hda_stream.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_controller.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_command.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_codec.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_stream.cpp -o ${CMAKE_BINARY_DIR}/hda_test_stream
    COMMAND ${CMAKE_BINARY_DIR}/hda_test_stream
    COMMAND_EXPAND_LISTS
    VERBATIM
)

add_custom_target(gfx3d_tests
    COMMAND sh ${KOS_ROOT_DIR}/tests/gfx3d/check_no_libgcc.sh $<TARGET_OBJECTS:gfx3d>
    COMMAND cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_raster.c ${GFX3D_SOURCES}
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_raster
    COMMAND cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_pipeline.c ${GFX3D_SOURCES} -lm
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_pipeline
    COMMAND cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_depth.c ${GFX3D_SOURCES} -lm
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_depth
    COMMAND cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_texture.c ${GFX3D_SOURCES} -lm
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_texture
    COMMAND cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_backend.c ${GFX3D_SOURCES} -lm
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_backend
    COMMAND ${CMAKE_BINARY_DIR}/gfx3d_test_raster
    COMMAND ${CMAKE_BINARY_DIR}/gfx3d_test_pipeline
    COMMAND ${CMAKE_BINARY_DIR}/gfx3d_test_depth
    COMMAND ${CMAKE_BINARY_DIR}/gfx3d_test_texture
    COMMAND ${CMAKE_BINARY_DIR}/gfx3d_test_backend
    DEPENDS gfx3d
    COMMAND_EXPAND_LISTS
    VERBATIM
)

function(add_app NAME)
    # C apps by default. add_app(NAME GFX3D) also links libgfx3d,
    # add_app(NAME VORBIS) the Ogg Vorbis decoder.
    set(EXTRA_OBJS "")
    set(EXTRA_TARGETS "")
    if("GFX3D" IN_LIST ARGN)
        set(EXTRA_OBJS $<TARGET_OBJECTS:gfx3d>)
    endif()
    if("VORBIS" IN_LIST ARGN)
        set(EXTRA_OBJS $<TARGET_OBJECTS:vorbis_dec>)
        set(EXTRA_TARGETS vorbis_dec)
    endif()
    add_library(${NAME}_obj OBJECT ${KOS_ROOT_DIR}/application/${NAME}.c)
    target_include_directories(${NAME}_obj PRIVATE ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/application)
    target_compile_options(${NAME}_obj PRIVATE -m32 -march=i386 -mno-sse -mno-mmx -mno-sse2 -ffreestanding -fno-builtin -fno-stack-protector)

    set(APP_ELF ${KOS_ROOT_DIR}/../disk/bin/${NAME}.elf)
    add_custom_command(
        OUTPUT ${APP_ELF}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_ROOT_DIR}/../disk/bin
        COMMAND ld -melf_i386 -e main -Ttext 0x01000000 -o ${APP_ELF} $<TARGET_OBJECTS:${NAME}_obj> ${EXTRA_OBJS} $<TARGET_OBJECTS:app_support_objs>
        DEPENDS ${NAME}_obj app_support_objs ${EXTRA_TARGETS} $<TARGET_OBJECTS:${NAME}_obj> ${EXTRA_OBJS} $<TARGET_OBJECTS:app_support_objs>
        VERBATIM
        COMMAND_EXPAND_LISTS
    )

    add_custom_target(${NAME}.elf ALL DEPENDS ${APP_ELF})
endfunction()

# Helper to add C++ apps
function(add_app_cpp NAME)
    add_library(${NAME}_obj OBJECT ${KOS_ROOT_DIR}/application/${NAME}.cpp)
    target_include_directories(${NAME}_obj PRIVATE ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/application)
    target_compile_options(${NAME}_obj PRIVATE -m32 -march=i386 -mno-sse -mno-mmx -mno-sse2 -ffreestanding -fno-builtin -fno-stack-protector -fno-exceptions -fno-rtti)

    set(APP_ELF ${KOS_ROOT_DIR}/../disk/bin/${NAME}.elf)
    add_custom_command(
        OUTPUT ${APP_ELF}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_ROOT_DIR}/../disk/bin
        COMMAND ld -melf_i386 -e main -Ttext 0x01000000 -o ${APP_ELF} $<TARGET_OBJECTS:${NAME}_obj> $<TARGET_OBJECTS:app_support_objs>
        DEPENDS ${NAME}_obj app_support_objs $<TARGET_OBJECTS:${NAME}_obj> $<TARGET_OBJECTS:app_support_objs>
        VERBATIM
        COMMAND_EXPAND_LISTS
    )

    add_custom_target(${NAME}.elf ALL DEPENDS ${APP_ELF})
endfunction()

add_app(hello)
add_app(echo)
add_app(ls)
add_app(mkdir)
add_app(memtest)
add_app(pwd)
add_app(cd)
add_app(free)
add_app(lshw)
add_app(clear)
add_app(init)
add_app(cat)
add_app(top)
add_app(ping)
add_app(mac)
add_app(traceroute)
add_app(reboot)
add_app(date)
add_app(shutdown)
add_app(mv)
add_app(tree)
add_app(process_monitor_app)
add_app(smpbench)
add_app(rm)
add_app(ide)
add_app(gfxtest)
add_app(audiodemo)
add_app(playwav)
add_app(fputest)
add_app(playogg VORBIS)
add_app(player VORBIS)
add_app(gfxdemo)
add_app(cube3d GFX3D)

# kcc, the C compiler: its runtime library (kcc_rt.c) is embedded as data and
# compiled by kcc itself together with every program.
add_library(kcc_obj OBJECT ${KOS_ROOT_DIR}/application/kcc.c)
target_include_directories(kcc_obj PRIVATE ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/application)
target_compile_options(kcc_obj PRIVATE -m32 -march=i386 -mno-sse -mno-mmx -mno-sse2 -ffreestanding -fno-builtin -fno-stack-protector -O1)
set(KCC_RT_OBJ ${CMAKE_BINARY_DIR}/kcc_rt.o)
add_custom_command(
    OUTPUT ${KCC_RT_OBJ}
    COMMAND ld -r -b binary -m elf_i386 -o ${KCC_RT_OBJ} kcc_rt.c
    WORKING_DIRECTORY ${KOS_ROOT_DIR}/application
    DEPENDS ${KOS_ROOT_DIR}/application/kcc_rt.c
    VERBATIM
)
set(KCC_ELF ${KOS_ROOT_DIR}/../disk/bin/kcc.elf)
add_custom_command(
    OUTPUT ${KCC_ELF}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_ROOT_DIR}/../disk/bin
    COMMAND ld -melf_i386 -z noexecstack -e main -Ttext 0x01000000 -o ${KCC_ELF} $<TARGET_OBJECTS:kcc_obj> ${KCC_RT_OBJ} $<TARGET_OBJECTS:app_support_objs>
    DEPENDS kcc_obj ${KCC_RT_OBJ} app_support_objs $<TARGET_OBJECTS:kcc_obj> $<TARGET_OBJECTS:app_support_objs>
    VERBATIM
    COMMAND_EXPAND_LISTS
)
add_custom_target(kcc.elf ALL DEPENDS ${KCC_ELF})
add_app(hardware_info_app)
add_app_cpp(lscpu)
add_app_cpp(kcursers_demo)
add_app_cpp(ifconfig)

# Convenience aggregate
add_app(ss)
add_app(sshd)

# Convenience aggregate
add_custom_target(apps DEPENDS hello.elf echo.elf ls.elf mkdir.elf memtest.elf pwd.elf cd.elf free.elf lshw.elf clear.elf init.elf cat.elf top.elf ping.elf mac.elf traceroute.elf reboot.elf date.elf shutdown.elf mv.elf tree.elf process_monitor_app.elf hardware_info_app.elf lscpu.elf kcursers_demo.elf ifconfig.elf ss.elf sshd.elf smpbench.elf rm.elf kcc.elf ide.elf gfxtest.elf gfxdemo.elf cube3d.elf audiodemo.elf playwav.elf fputest.elf playogg.elf player.elf)

# Ensure apps are built before kernel
add_dependencies(kernel_bin apps)

# -----------------------
# ISO generation
# -----------------------
set(ISO_DIR ${CMAKE_BINARY_DIR}/iso)
set(ISO_BOOT_DIR ${ISO_DIR}/boot)
set(ISO_GRUB_DIR ${ISO_BOOT_DIR}/grub)
set(ISO_OUT ${CMAKE_BINARY_DIR}/mykernel.iso)

add_custom_command(
    OUTPUT ${ISO_OUT}
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${ISO_DIR}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${ISO_GRUB_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy ${KERNEL_BIN} ${ISO_BOOT_DIR}/mykernel.bin
    COMMAND ${CMAKE_COMMAND} -E copy ${KOS_ROOT_DIR}/arch/x86/boot/grub-cmake.cfg ${ISO_GRUB_DIR}/grub.cfg
    COMMAND grub-mkrescue --output=${ISO_OUT} ${ISO_DIR}
    DEPENDS kernel_bin ${KERNEL_BIN} ${KOS_ROOT_DIR}/arch/x86/boot/grub-cmake.cfg
    VERBATIM
)

add_custom_target(iso DEPENDS ${ISO_OUT})

# Optional: also copy ISO to ../output like the Makefile
add_custom_command(TARGET iso POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_ROOT_DIR}/../output
    COMMAND ${CMAKE_COMMAND} -E copy ${ISO_OUT} ${KOS_ROOT_DIR}/../output/mykernel.iso
)

# -----------------------
# QEMU helpers
# -----------------------
# Define disk image path early so qemu targets can reference it
set(DISK_IMG ${KOS_ROOT_DIR}/../disk.img)

# Processors the guest gets (KOs starts all of them, see docs/smp.md).
# Override with: cmake -DKOS_CPUS=8 ..   (KOs handles up to 16)
set(KOS_CPUS 4 CACHE STRING "Number of CPUs QEMU gives the guest")
if(KOS_CPUS LESS 1 OR KOS_CPUS GREATER 16)
    message(FATAL_ERROR "KOS_CPUS must be between 1 and 16 (got ${KOS_CPUS})")
endif()

# Network configuration for E1000 NIC with user-mode networking (NAT)
set(QEMU_NET_OPTS -netdev user,id=net0 -device e1000,netdev=net0)
# Audio profile (#33), opt-in; normal runs get no sound card at all.
#   -DKOS_AUDIO=off   (default) no audio device
#   -DKOS_AUDIO=wav   Intel HDA, output written to <build>/kos-audio.wav (headless/CI)
#   -DKOS_AUDIO=none  Intel HDA, output discarded (driver only)
#   -DKOS_AUDIO=pa | pipewire | alsa | sdl | coreaudio | dsound
#                     Intel HDA played through that host backend, to listen locally
# The "audio-test" target boots headless and checks a tone automatically.
set(KOS_AUDIO "off" CACHE STRING "QEMU audio profile: off, wav, none, or a host backend (pa, pipewire, alsa, sdl, ...)")
set(QEMU_AUDIO_OPTS)
if(KOS_AUDIO STREQUAL "wav")
    set(QEMU_AUDIO_OPTS -audiodev wav,id=snd0,path=${CMAKE_BINARY_DIR}/kos-audio.wav -device intel-hda -device hda-duplex,audiodev=snd0)
elseif(NOT KOS_AUDIO STREQUAL "off" AND NOT KOS_AUDIO STREQUAL "")
    set(QEMU_AUDIO_OPTS -audiodev ${KOS_AUDIO},id=snd0 -device intel-hda -device hda-duplex,audiodev=snd0)
endif()
add_custom_target(audio-test
    COMMAND python3 ${KOS_ROOT_DIR}/../tools/audio_test.py run --iso ${ISO_OUT} --out ${CMAKE_BINARY_DIR}/audio-test
    DEPENDS ${ISO_OUT}
    USES_TERMINAL
    COMMENT "Booting KOs headless with Intel HDA -> WAV and checking a 440 Hz tone")
set(QEMU_NET_OPTS_INBOUND -netdev user,id=net0,hostfwd=tcp::5555-:5555,hostfwd=udp::5555-:5555 -device e1000,netdev=net0)

add_custom_target(qemu
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga vmware -machine usb=off -serial mon:stdio ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso diskimg
    USES_TERMINAL
)

add_custom_target(qemu-vvfat
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=fat:rw:${KOS_ROOT_DIR}/disk,format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display sdl,gl=off -machine usb=off -serial mon:stdio ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso
    USES_TERMINAL
)

# Read-only QEMU run (avoids write-lock on disk.img). Good for quick boot/log checks.
add_custom_target(qemu-ro
    COMMAND qemu-system-i386 -snapshot -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display sdl,gl=off -machine usb=off -serial mon:stdio ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso
    USES_TERMINAL
)

add_custom_target(debug
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=fat:rw:${KOS_ROOT_DIR}/disk,format=raw,if=ide,index=0 -s -S -m 512 -smp ${KOS_CPUS} -accel tcg,thread=single -display sdl,gl=off -machine usb=off -serial mon:stdio ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso
    USES_TERMINAL
)

add_custom_target(gdb
    COMMAND ${CMAKE_COMMAND} -E echo ">>> Start Qemu in Debug && GDB mode..."
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=fat:rw:${KOS_ROOT_DIR}/disk,format=raw,if=ide,index=0 -s -S -m 512 -smp ${KOS_CPUS} -accel tcg,thread=single -display sdl,gl=off -machine usb=off -serial mon:stdio ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS} &
    COMMAND sleep 1
    COMMAND gdb -x ${KOS_ROOT_DIR}/.gdbinit
    DEPENDS iso
    USES_TERMINAL
)

# Alternative QEMU runs for different host/display/input setups
# - qemu-gtk: Uses GTK display backend and VMware SVGA (GPU backend); good on WSL/Wayland
# - qemu-usb: Same as gtk but enables USB keyboard/mouse (your OS needs USB stack)
add_custom_target(qemu-gtk
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga vmware -machine usb=off -serial file:${CMAKE_BINARY_DIR}/serial.log ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso diskimg
    USES_TERMINAL
    COMMAND ${CMAKE_COMMAND} -E echo "Serial output saved to: ${CMAKE_BINARY_DIR}/serial.log"
)

# Same as qemu-gtk but with the plain Bochs/std VGA card (no GPU acceleration,
# CPU compositor path). Useful to compare against the VMware SVGA backend.
add_custom_target(qemu-gtk-std
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga std -machine usb=off -serial file:${CMAKE_BINARY_DIR}/serial.log ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso diskimg
    USES_TERMINAL
)

add_custom_target(qemu-gtk-view
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga vmware -machine usb=off -serial file:${CMAKE_BINARY_DIR}/serial.log ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS} &
    COMMAND sleep 2
    COMMAND tail -f ${CMAKE_BINARY_DIR}/serial.log
    DEPENDS iso diskimg
    USES_TERMINAL
)

add_custom_target(qemu-usb
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga vmware -machine usb=on -device usb-kbd -device usb-mouse -serial file:${CMAKE_BINARY_DIR}/serial.log ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso diskimg
    USES_TERMINAL
    COMMAND ${CMAKE_COMMAND} -E echo "Serial output saved to: ${CMAKE_BINARY_DIR}/serial.log"
)

# Debug-focused QEMU run with verbose logging and snapshot mode (no disk writes)
add_custom_target(qemu-log
    COMMAND qemu-system-i386 -snapshot -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga vmware -machine usb=off -serial mon:stdio -no-reboot -no-shutdown -d guest_errors,int
    DEPENDS iso diskimg
    USES_TERMINAL
)

# Headless inbound traffic diagnostic run:
# host can connect to localhost:5555 (TCP/UDP) to force inbound packets toward guest.
add_custom_target(qemu-inbound-test
    COMMAND qemu-system-i386 -snapshot -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display none -serial file:${CMAKE_BINARY_DIR}/serial-inbound.log -monitor none ${QEMU_NET_OPTS_INBOUND}
    DEPENDS iso diskimg
    USES_TERMINAL
)

# -----------------------
set(DISK_IMG ${KOS_ROOT_DIR}/../disk.img)

add_custom_command(
    OUTPUT ${DISK_IMG}
    COMMAND ${CMAKE_COMMAND} -E echo "Creating FAT32 disk image at ${DISK_IMG}"
    COMMAND ${CMAKE_COMMAND} -E remove -f ${DISK_IMG}
    COMMAND dd if=/dev/zero of=${DISK_IMG} bs=1M count=128
    COMMAND mkfs.vfat -F 32 -n KOS_DISK ${DISK_IMG}
        # Prefer mtools if available; else fallback to loop-mount (requires sudo)
        COMMAND /bin/sh -c "if command -v mmd >/dev/null 2>&1 && mmd -V >/dev/null 2>&1; then \
                echo 'Using mtools to populate disk'; \
                MTOOLS_NO_VFAT=1 mmd -i ${DISK_IMG} ::/BIN || true; \
                MTOOLS_NO_VFAT=1 mmd -i ${DISK_IMG} ::/HOME || true; \
                MTOOLS_NO_VFAT=1 mmd -i ${DISK_IMG} ::/ETC || true; \
                for f in ${KOS_ROOT_DIR}/../disk/bin/*.elf; do \
                    n=$(basename $f .elf | cut -c1-8 | tr a-z A-Z); \
                    MTOOLS_NO_VFAT=1 mcopy -o -i ${DISK_IMG} $f ::/BIN/$n.ELF || true; \
                done; \
                if ls ${KOS_ROOT_DIR}/../disk/etc/*.CFG >/dev/null 2>&1; then \
                    MTOOLS_NO_VFAT=1 mcopy -i ${DISK_IMG} ${KOS_ROOT_DIR}/../disk/etc/*.CFG ::/ETC/ 2>/dev/null || true; \
                fi; \
                MTOOLS_NO_VFAT=1 mmd -i ${DISK_IMG} ::/ETC/INIT.D || true; \
                if [ -d ${KOS_ROOT_DIR}/../disk/etc/init.d ]; then \
                    MTOOLS_NO_VFAT=1 mcopy -i ${DISK_IMG} ${KOS_ROOT_DIR}/../disk/etc/init.d/* ::/ETC/INIT.D/ 2>/dev/null || true; \
                fi; \
                MTOOLS_NO_VFAT=1 mmd -i ${DISK_IMG} ::/USR ::/USR/SHARE ::/USR/SHARE/DESKTOP || true; \
                if [ -d ${KOS_ROOT_DIR}/../disk/usr/share/desktop ]; then \
                    MTOOLS_NO_VFAT=1 mcopy -i ${DISK_IMG} ${KOS_ROOT_DIR}/../disk/usr/share/desktop/* ::/USR/SHARE/DESKTOP/ 2>/dev/null || true; \
                fi; \
                MTOOLS_NO_VFAT=1 mmd -i ${DISK_IMG} ::/USR/SHARE/SOUNDS || true; \
                if [ -d ${KOS_ROOT_DIR}/../disk/usr/share/sounds ]; then \
                    MTOOLS_NO_VFAT=1 mcopy -i ${DISK_IMG} ${KOS_ROOT_DIR}/../disk/usr/share/sounds/* ::/USR/SHARE/SOUNDS/ 2>/dev/null || true; \
                fi; \
                MTOOLS_NO_VFAT=1 mmd -i ${DISK_IMG} ::/HOME/EXAMPLES || true; \
                if [ -d ${KOS_ROOT_DIR}/../disk/home/examples ]; then \
                    MTOOLS_NO_VFAT=1 mcopy -s -i ${DISK_IMG} ${KOS_ROOT_DIR}/../disk/home/examples/* ::/HOME/EXAMPLES/ 2>/dev/null || true; \
                fi; \
            else \
                echo 'mtools unavailable; using loop-mount (sudo)'; \
                mkdir -p ${KOS_ROOT_DIR}/.diskmnt; \
                sudo mount -o loop ${DISK_IMG} ${KOS_ROOT_DIR}/.diskmnt; \
                sudo mkdir -p ${KOS_ROOT_DIR}/.diskmnt/BIN ${KOS_ROOT_DIR}/.diskmnt/HOME ${KOS_ROOT_DIR}/.diskmnt/ETC; \
                sudo cp ${KOS_ROOT_DIR}/../disk/bin/*.elf ${KOS_ROOT_DIR}/.diskmnt/BIN/ 2>/dev/null || true; \
                if ls ${KOS_ROOT_DIR}/../disk/etc/*.CFG >/dev/null 2>&1; then \
                    sudo cp ${KOS_ROOT_DIR}/../disk/etc/*.CFG ${KOS_ROOT_DIR}/.diskmnt/ETC/ 2>/dev/null || true; \
                fi; \
                sudo mkdir -p ${KOS_ROOT_DIR}/.diskmnt/ETC/INIT.D; \
                if [ -d ${KOS_ROOT_DIR}/../disk/etc/init.d ]; then \
                    sudo cp ${KOS_ROOT_DIR}/../disk/etc/init.d/* ${KOS_ROOT_DIR}/.diskmnt/ETC/INIT.D/ 2>/dev/null || true; \
                fi; \
                sudo mkdir -p ${KOS_ROOT_DIR}/.diskmnt/USR/SHARE/DESKTOP; \
                if [ -d ${KOS_ROOT_DIR}/../disk/usr/share/desktop ]; then \
                    sudo cp ${KOS_ROOT_DIR}/../disk/usr/share/desktop/* ${KOS_ROOT_DIR}/.diskmnt/USR/SHARE/DESKTOP/ 2>/dev/null || true; \
                fi; \
                sudo mkdir -p ${KOS_ROOT_DIR}/.diskmnt/USR/SHARE/SOUNDS; \
                if [ -d ${KOS_ROOT_DIR}/../disk/usr/share/sounds ]; then \
                    sudo cp ${KOS_ROOT_DIR}/../disk/usr/share/sounds/* ${KOS_ROOT_DIR}/.diskmnt/USR/SHARE/SOUNDS/ 2>/dev/null || true; \
                fi; \
                sudo mkdir -p ${KOS_ROOT_DIR}/.diskmnt/HOME/EXAMPLES; \
                if [ -d ${KOS_ROOT_DIR}/../disk/home/examples ]; then \
                    sudo cp -R ${KOS_ROOT_DIR}/../disk/home/examples/* ${KOS_ROOT_DIR}/.diskmnt/HOME/EXAMPLES/ 2>/dev/null || true; \
                fi; \
                sync; \
                sudo umount ${KOS_ROOT_DIR}/.diskmnt; \
                rmdir ${KOS_ROOT_DIR}/.diskmnt; \
            fi"
    DEPENDS apps
    VERBATIM
)

add_custom_target(diskimg DEPENDS ${DISK_IMG})

# -----------------------
# Optional: Convert raw disk.img to VirtualBox VDI
# Requires: VBoxManage available in PATH
# Usage: make vdi
# -----------------------
set(DISK_VDI ${KOS_ROOT_DIR}/disk.vdi)

add_custom_command(
    OUTPUT ${DISK_VDI}
    COMMAND ${CMAKE_COMMAND} -E echo "Converting raw disk image to VDI: ${DISK_IMG} -> ${DISK_VDI}"
    COMMAND /bin/sh -c "if command -v VBoxManage >/dev/null 2>&1; then \
            VBoxManage convertfromraw ${DISK_IMG} ${DISK_VDI} --format VDI; \
        else \
            echo 'VBoxManage not found. Install VirtualBox or ensure VBoxManage is in PATH.'; \
            exit 1; \
        fi"
    DEPENDS ${DISK_IMG}
    VERBATIM
)

add_custom_target(vdi DEPENDS ${DISK_VDI})

# -----------------------
# Doxygen documentation
# -----------------------
find_package(Doxygen QUIET)
if (DOXYGEN_FOUND)
    set(DOXYGEN_IN ${KOS_ROOT_DIR}/Doxyfile)
    set(DOXYGEN_OUT ${KOS_ROOT_DIR}/docs/html/index.html)

    add_custom_command(
        OUTPUT ${DOXYGEN_OUT}
        COMMAND ${DOXYGEN_EXECUTABLE} ${DOXYGEN_IN}
        WORKING_DIRECTORY ${KOS_ROOT_DIR}
        COMMENT "Generating API documentation with Doxygen"
        DEPENDS ${DOXYGEN_IN}
        VERBATIM
    )

    add_custom_target(docs DEPENDS ${DOXYGEN_OUT})

    add_custom_target(docs-clean
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${KOS_ROOT_DIR}/docs
        COMMENT "Cleaning Doxygen documentation"
    )
else()
    message(STATUS "Doxygen not found. 'docs' target will be unavailable.")
endif()