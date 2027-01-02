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

# Global compile flags mirroring the Makefile. The CPU flags come from the
# architecture profile (kernel/cmake/arch/i386.cmake, #379).
if(NOT KOS_ARCH STREQUAL "i386")
    message(FATAL_ERROR "kernel/cmake is the i386 build; configure KOS_ARCH=${KOS_ARCH} from the top directory")
endif()
set(COMMON_32_FLAGS "${KOS_ARCH_C_FLAGS}")
set(COMMON_NOSTDLIB_FLAGS "-nostdlib -ffreestanding -fno-builtin -fno-stack-protector")
set(CXX_NO_CXXRTTI_EXC "-fno-rtti -fno-exceptions -fno-use-cxa-atexit -fno-leading-underscore -Wno-write-strings")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${COMMON_32_FLAGS} ${COMMON_NOSTDLIB_FLAGS}")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${COMMON_32_FLAGS} ${COMMON_NOSTDLIB_FLAGS} ${CXX_NO_CXXRTTI_EXC}")
# Use -m32 (not --32) so gcc/cc assembles 32-bit
set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} ${KOS_ARCH_ASM_FLAGS}")

# Apply launchers to direct compiler invocations as well as native targets.
# CI's separate build directories (normal, probes, ABI, NET profiles) also
# use separate ccache namespaces. Compiler flags and headers remain hashed.
if("$ENV{KOS_CI_CCACHE}" STREQUAL "1" AND NOT "$ENV{KOS_CCACHE_EXECUTABLE}" STREQUAL "")
    get_filename_component(KOS_CACHE_PROFILE "${CMAKE_BINARY_DIR}" NAME)
    set(CMAKE_C_COMPILER_LAUNCHER "${CMAKE_COMMAND};-E;env;CCACHE_NAMESPACE=kos-${KOS_CACHE_PROFILE};$ENV{KOS_CCACHE_EXECUTABLE}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_C_COMPILER_LAUNCHER}")
endif()
set(KOS_HOST_COMPILE python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py")

# CI consumers use only a manifest-verified read-only copy of one specific
# image profile. Normal/local builds leave this setting empty.
set(KOS_CI_PREBUILT_PROFILE "" CACHE STRING "Internal CI verified image profile")
if(KOS_CI_PREBUILT_PROFILE AND NOT KOS_CI_PREBUILT_PROFILE MATCHES "^(normal|ring3-probes|ring3-media)$")
    message(FATAL_ERROR "Unknown CI prebuilt image profile")
endif()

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

# Exclude the app-only journaling stubs from the kernel: services/service_manager.cpp
# defines the real LogToJournal* (both the kos::console and the C names)
list(REMOVE_ITEM KERNEL_CPP_SOURCES
    ${KOS_SRC_DIR}/console/log_to_journal.cpp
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
    ${KOS_ROOT_DIR}/arch/x86/hardware/interrupts/user_syscall.cpp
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
    ${KOS_ROOT_DIR}/arch/x86/memory/tss_stack.cpp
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
    ${KOS_SRC_DIR}/console/text_ide_frontend.c
    ${KERNEL_CPP_SOURCES}
    ${KERNEL_ASM_SOURCES}
    ${ARCH_X86_SOURCES}
    ${KOS_ROOT_DIR}/src/lib/libc/string.c
    ${KOS_ROOT_DIR}/src/libc/stdio.c
)
separate_arguments(KOS_ARCH_C_FLAG_LIST UNIX_COMMAND "${KOS_ARCH_C_FLAGS}")
target_compile_options(kernel_objs PRIVATE ${KOS_ARCH_C_FLAG_LIST})
target_compile_definitions(kernel_objs PRIVATE KOS_INPUT_DEBUG=$<IF:$<BOOL:${KOS_INPUT_DEBUG}>,1,0>)
option(KOS_ENTROPY_TEST "Build a separate, deterministic QEMU-only entropy syscall" OFF)
if(KOS_ENTROPY_TEST)
    set_source_files_properties(
        "${KOS_SRC_DIR}/kernel/seed_entropy.cpp"
        "${KOS_ROOT_DIR}/arch/x86/hardware/interrupts/user_syscall.cpp"
        PROPERTIES COMPILE_DEFINITIONS KOS_ENTROPY_TEST)
endif()

option(KOS_E1000_RECOVERY_TEST "Enable the isolated e1000 watchdog/link fixture" OFF)
if(KOS_E1000_RECOVERY_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_E1000_RECOVERY_TEST)
endif()

option(KOS_TCP_LWIP "Build the experimental lwIP IPv4/TCP port" OFF)
option(KOS_TCP_LWIP_TEST "Enable the private QEMU TCP smoke fixture" OFF)
option(KOS_TCP_MEMORY_TEST "Measure memory use of the private TCP client fixture" OFF)
if(KOS_TCP_MEMORY_TEST)
    if(NOT KOS_TCP_LWIP_TEST)
        message(FATAL_ERROR "KOS_TCP_MEMORY_TEST requires KOS_TCP_LWIP_TEST")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_TCP_MEMORY_TEST)
endif()
option(KOS_TCP_MAILBOX_TEST "Test the TCP worker mailbox with private QEMU peers" OFF)
option(KOS_TCP_SERVER_TEST "Enable only the private QEMU IPv4 echo listener" OFF)
option(KOS_TCP_SS_TEST "Expose a read-only TCP snapshot for private fixtures" OFF)
if(KOS_TCP_SERVER_TEST)
    if(NOT KOS_TCP_LWIP OR KOS_TCP_LWIP_TEST OR KOS_TCP_MAILBOX_TEST)
        message(FATAL_ERROR "KOS_TCP_SERVER_TEST requires lwIP and a separate fixture image")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_TCP_SERVER_TEST)
endif()
if(KOS_TCP_MAILBOX_TEST AND (NOT KOS_TCP_LWIP OR KOS_TCP_LWIP_TEST))
    message(FATAL_ERROR "KOS_TCP_MAILBOX_TEST requires lwIP and a separate fixture image")
endif()
if(KOS_TCP_MAILBOX_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_TCP_MAILBOX_TEST)
endif()
option(KOS_RING3_TCP_TEST "Expose isolated TCP only to the private Ring 3 test probes" OFF)
option(KOS_TCP_PASSIVE_TEST "Enable only the private TCP passive mailbox fixture" OFF)
option(KOS_RING3_PASSIVE_TEST "Opt in to the private Ring 3 passive TCP probe" OFF)
option(KOS_RING3_LOOPBACK_TEST "Test Ring 3 accept through guest-only TCP loopback" OFF)
option(KOS_RING3_LOOPBACK_PAIR_TEST "Test TCP between two guest-local Ring 3 processes" OFF)
option(KOS_RING3_TCP_MEMORY_TEST "Measure isolated Ring 3 TCP memory" OFF)
if(KOS_RING3_TCP_MEMORY_TEST)
    if(NOT KOS_RING3_LOOPBACK_PAIR_TEST)
        message(FATAL_ERROR "KOS_RING3_TCP_MEMORY_TEST requires the guest-only Ring 3 pair fixture")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_TCP_MEMORY_TEST)
endif()
if(KOS_RING3_LOOPBACK_PAIR_TEST)
    if(NOT KOS_RING3_LOOPBACK_TEST)
        message(FATAL_ERROR "KOS_RING3_LOOPBACK_PAIR_TEST requires guest-only loopback")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_LOOPBACK_PAIR_TEST)
endif()
if(KOS_RING3_LOOPBACK_TEST)
    if(NOT KOS_RING3_PASSIVE_TEST OR KOS_TCP_SS_TEST)
        message(FATAL_ERROR "KOS_RING3_LOOPBACK_TEST requires a separate passive Ring 3 image")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_LOOPBACK_TEST)
endif()
if(KOS_RING3_PASSIVE_TEST)
    if(NOT KOS_TCP_PASSIVE_TEST OR NOT KOS_RING3_TCP_TEST)
        message(FATAL_ERROR "KOS_RING3_PASSIVE_TEST requires a separate passive Ring 3 fixture")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_PASSIVE_TEST)
endif()
if(KOS_TCP_PASSIVE_TEST)
    if(NOT KOS_TCP_MAILBOX_TEST OR (KOS_RING3_TCP_TEST AND NOT KOS_RING3_PASSIVE_TEST))
        message(FATAL_ERROR "KOS_TCP_PASSIVE_TEST needs the mailbox worker and a separate fixture image")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_TCP_PASSIVE_TEST)
endif()
if(KOS_RING3_TCP_TEST)
    if(NOT KOS_TCP_MAILBOX_TEST)
        message(FATAL_ERROR "KOS_RING3_TCP_TEST requires KOS_TCP_MAILBOX_TEST")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_TCP_TEST)
endif()
if(KOS_TCP_SS_TEST)
    if(NOT KOS_TCP_SERVER_TEST AND NOT KOS_RING3_TCP_TEST)
        message(FATAL_ERROR "KOS_TCP_SS_TEST requires the private TCP server or Ring 3 client fixture")
    endif()
    target_compile_definitions(kernel_objs PRIVATE KOS_TCP_SS_TEST)
endif()
if(KOS_TCP_LWIP_TEST AND NOT KOS_TCP_LWIP)
    message(FATAL_ERROR "KOS_TCP_LWIP_TEST requires KOS_TCP_LWIP")
endif()
option(KOS_USER_TCP_LOCAL "Enable explicitly authorized application TCP on localhost only" OFF)
option(KOS_USER_TCP_E1000 "Allow an explicitly authorized server on the private e1000 test link" OFF)
option(KOS_USER_TCP_CLIENT "Allow explicitly authorized TCP clients on the private e1000 test link" OFF)
option(KOS_USER_NET_PRIVATE "Allow separate DNS and TCP grants in one private application image" OFF)
option(KOS_USER_NET_WEB "Enable explicitly granted Ring 3 DNS and outbound web TCP" OFF)
# Normal builds include the root-only LAN diagnostic. Explicit fixture and
# application profiles retain their independent endpoint/grant policies.
option(KOS_NORMAL_PORTCHECK "Package bounded LAN diagnostics in normal images" ON)
option(KOS_USER_PORTCHECK "Explicitly select the legacy diagnostic profile" OFF)
set(KOS_SPECIAL_PROFILE OFF)
get_cmake_property(KOS_PROFILE_VARIABLES VARIABLES)
foreach(flag IN LISTS KOS_PROFILE_VARIABLES)
    if(flag MATCHES "^KOS_.*_TEST$" AND ${flag})
        set(KOS_SPECIAL_PROFILE ON)
    endif()
endforeach()
if(KOS_USER_NET_WEB OR KOS_USER_NET_PRIVATE OR KOS_USER_TCP_CLIENT OR
   KOS_USER_TCP_LOCAL OR KOS_USER_TCP_E1000 OR KOS_USER_DNS_PRIVATE)
    set(KOS_SPECIAL_PROFILE ON)
endif()
if(KOS_NORMAL_PORTCHECK AND NOT KOS_SPECIAL_PROFILE)
    set(KOS_USER_PORTCHECK ON)
    set(KOS_TCP_LWIP ON)
endif()
if(KOS_USER_PORTCHECK)
    if(KOS_USER_NET_WEB OR KOS_USER_NET_PRIVATE OR KOS_USER_TCP_CLIENT OR KOS_USER_TCP_LOCAL OR KOS_USER_TCP_E1000)
        message(FATAL_ERROR "Portcheck is a separate diagnostic profile")
    endif()
    # Reuse the web broker, entropy and tuple filtering; the diagnostic
    # profile replaces its grants and endpoint policy, not the web profile.
    set(KOS_USER_NET_WEB ON)
    # The browser uses the same DNS implementation as the application
    # profiles below, with the separate TcpBrowser grant.
    target_compile_definitions(kernel_objs PRIVATE KOS_USER_PORTCHECK)
    # The web server's listener (#615): only the verified image with the
    # TcpWebServer role, in its own mailbox (kernel/docs/tcp-server-listen.md)
    target_compile_definitions(kernel_objs PRIVATE KOS_USER_TCP_SERVER)
endif()
if(KOS_USER_NET_WEB)
    if(KOS_USER_NET_PRIVATE)
        message(FATAL_ERROR "Choose either web egress or the private reference profile")
    endif()
    # Same bounded per-process brokers and entropy implementation.
    set(KOS_USER_NET_PRIVATE ON)
    target_compile_definitions(kernel_objs PRIVATE KOS_USER_NET_WEB)
endif()
if(KOS_USER_TCP_LOCAL OR KOS_USER_TCP_E1000 OR KOS_USER_TCP_CLIENT OR KOS_USER_NET_PRIVATE)
    if((KOS_USER_TCP_LOCAL AND KOS_USER_TCP_E1000) OR (KOS_USER_TCP_CLIENT AND (KOS_USER_TCP_LOCAL OR KOS_USER_TCP_E1000)) OR (KOS_USER_NET_PRIVATE AND (KOS_USER_TCP_LOCAL OR KOS_USER_TCP_E1000 OR KOS_USER_TCP_CLIENT)))
        message(FATAL_ERROR "TCP application profiles are mutually exclusive")
    endif()
    if(NOT KOS_TCP_LWIP OR KOS_TCP_LWIP_TEST OR KOS_TCP_MAILBOX_TEST OR KOS_TCP_SERVER_TEST OR KOS_TCP_SS_TEST OR KOS_RING3_TCP_TEST OR KOS_TCP_PASSIVE_TEST OR KOS_RING3_PASSIVE_TEST OR KOS_RING3_LOOPBACK_TEST OR KOS_RING3_LOOPBACK_PAIR_TEST)
        message(FATAL_ERROR "TCP application profiles require lwIP and must not mix with TCP fixtures")
    endif()
    # Reuse the internal mailbox/loopback implementation without building
    # fixture user executables or dispatching private test opcodes.
    target_compile_definitions(kernel_objs PRIVATE KOS_TCP_MAILBOX_TEST KOS_RING3_TCP_TEST)
    if(KOS_USER_TCP_CLIENT OR KOS_USER_NET_PRIVATE)
        target_compile_definitions(kernel_objs PRIVATE KOS_USER_TCP_CLIENT)
        if(KOS_USER_NET_PRIVATE)
            target_compile_definitions(kernel_objs PRIVATE KOS_USER_NET_PRIVATE)
        endif()
    else()
        target_compile_definitions(kernel_objs PRIVATE KOS_TCP_PASSIVE_TEST KOS_RING3_PASSIVE_TEST)
        if(KOS_USER_TCP_LOCAL)
            target_compile_definitions(kernel_objs PRIVATE KOS_USER_TCP_LOCAL
                KOS_RING3_LOOPBACK_TEST KOS_RING3_LOOPBACK_PAIR_TEST)
        else()
            target_compile_definitions(kernel_objs PRIVATE KOS_USER_TCP_E1000)
        endif()
    endif()
endif()
if(KOS_TCP_LWIP)
    set(LWIP_ROOT "${KOS_ROOT_DIR}/vendor/lwip")
    set(LWIP_C "${LWIP_ROOT}/src/core")
    target_sources(kernel_objs PRIVATE
        "${LWIP_C}/def.c" "${LWIP_C}/inet_chksum.c" "${LWIP_C}/init.c"
        "${LWIP_C}/ip.c" "${LWIP_C}/mem.c" "${LWIP_C}/memp.c"
        "${LWIP_C}/netif.c" "${LWIP_C}/pbuf.c" "${LWIP_C}/stats.c"
        "${LWIP_C}/tcp.c" "${LWIP_C}/tcp_in.c" "${LWIP_C}/tcp_out.c"
        "${LWIP_C}/timeouts.c" "${LWIP_C}/ipv4/ip4.c" "${LWIP_C}/ipv4/ip4_addr.c")
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/ports/lwip" "${LWIP_ROOT}/src/include")
    target_compile_definitions(kernel_objs PRIVATE KOS_TCP_LWIP)
    if(KOS_TCP_LWIP_TEST)
        target_compile_definitions(kernel_objs PRIVATE KOS_TCP_LWIP_TEST)
    endif()
endif()

option(KOS_E1000_TX_TEST "Enable the isolated e1000 TX DMA probe" OFF)
if(KOS_E1000_TX_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_E1000_TX_TEST)
endif()

option(KOS_E1000_RX_TEST "Enable the isolated e1000 RX/TX DMA integration test" OFF)
if(KOS_E1000_RX_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_E1000_RX_TEST)
endif()

option(KOS_VFAT_READ_TEST "Enable the VFAT QEMU read-only fixture probe" OFF)
if(KOS_VFAT_READ_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_VFAT_READ_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
endif()
option(KOS_NATIVE_QUEUE_DESKTOP_TEST "Enable isolated simulated native GPU desktop queue probe" OFF)
if(KOS_NATIVE_QUEUE_DESKTOP_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_NATIVE_QUEUE_DESKTOP_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
endif()
option(KOS_RING3_PAGING_TEST "Enable the Ring 3 paging probe" OFF)
if(KOS_RING3_PAGING_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_PAGING_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
endif()
option(KOS_RING3_TSS_TEST "Enable the Ring 3 TSS probe" OFF)
if(KOS_RING3_TSS_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_TSS_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
    target_sources(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests/ring3_tss_probe.s")
endif()
option(KOS_RING3_CONTEXT_TEST "Enable the single-CPU Ring 3 scheduler probe" OFF)
if(KOS_RING3_CONTEXT_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_CONTEXT_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
    target_sources(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests/ring3_context_probe.s")
endif()
option(KOS_RING3_FAULT_TEST "Enable the single-CPU Ring 3 fault-policy probe" OFF)
if(KOS_RING3_FAULT_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_FAULT_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
    target_sources(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests/ring3_fault_probe.s")
endif()
option(KOS_RING3_UACCESS_TEST "Enable the single-CPU Ring 3 copy probe" OFF)
if(KOS_RING3_UACCESS_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_UACCESS_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
    target_sources(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests/ring3_uaccess_probe.s")
endif()
option(KOS_RING3_SYSCALL_TEST "Enable the single-CPU Ring 3 syscall probe" OFF)
if(KOS_RING3_SYSCALL_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_SYSCALL_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
    target_sources(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests/ring3_syscall_probe.S")
endif()
option(KOS_RING3_ELF_TEST "Enable the single-CPU Ring 3 ELF loader probe" OFF)
if(KOS_RING3_ELF_TEST)
    set(ELF_TEST_SRC "${KOS_ROOT_DIR}/../tools/tests")
    set(KOS_RING3_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/ring3-elf-fixture.elf")
    set(ELF_TEST_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/ring3-elf-fixture.o")
    set(ELF_EMBED_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/ring3-elf-embedded.S")
    add_custom_command(OUTPUT "${KOS_RING3_FIXTURE}"
        COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
                "${ELF_TEST_SRC}/ring3_elf_app.S" -o "${ELF_TEST_OBJECT}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
                -T "${ELF_TEST_SRC}/ring3_elf_app.ld" -o "${KOS_RING3_FIXTURE}" "${ELF_TEST_OBJECT}"
        DEPENDS "${ELF_TEST_SRC}/ring3_elf_app.S" "${ELF_TEST_SRC}/ring3_elf_app.ld"
                "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
        VERBATIM)
    configure_file("${ELF_TEST_SRC}/ring3_elf_embedded.S.in" "${ELF_EMBED_SOURCE}" @ONLY)
    set_source_files_properties("${ELF_EMBED_SOURCE}" PROPERTIES OBJECT_DEPENDS "${KOS_RING3_FIXTURE}")
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_ELF_TEST)
    target_include_directories(kernel_objs PRIVATE "${ELF_TEST_SRC}")
    target_sources(kernel_objs PRIVATE "${ELF_EMBED_SOURCE}")
endif()
option(KOS_RING3_MIGRATE_TEST "Enable the Ring 3 migration probe (#324)" OFF)
if(KOS_RING3_MIGRATE_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_MIGRATE_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
    target_sources(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests/ring3_migrate_probe.S")
endif()
option(KOS_SMP_BALANCE_TEST "Enable the SMP placement and rebalancing probe (#323)" OFF)
if(KOS_SMP_BALANCE_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_SMP_BALANCE_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
endif()
option(KOS_RING3_SMP_TEST "Enable the Ring 3 SMP scheduling probe" OFF)
if(KOS_RING3_SMP_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_SMP_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
    target_sources(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests/ring3_smp_probe.S")
endif()
option(KOS_RING3_KCC_TEST "Enable isolated graphical KCC test markers" OFF)
if(KOS_RING3_KCC_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_KCC_TEST)
endif()

option(KOS_RING3_PROCESS_TEST "Enable the Ring 3 process/terminal probe" OFF)
if(KOS_RING3_PROCESS_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_PROCESS_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
endif()
target_include_directories(kernel_objs PRIVATE ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR} ${KOS_ROOT_DIR}/libgfx3d)

# Build the bundled Ring 3 demo as a separate freestanding ELF32. Only
# the explicitly selected shell command starts it in an isolated space.
set(KOS_USER_HELLO_DEFINES)
if(KOS_USER_PORTCHECK)
    list(APPEND KOS_USER_HELLO_DEFINES -DKOS_USER_PORTCHECK)
endif()
# The standalone Ring 3 ELF uses the same wire format as the NIC-less
# kernel fixture; do not enable the e1000 sustained transfer in that ELF.
if(KOS_RING3_LOOPBACK_TEST)
    list(APPEND KOS_USER_HELLO_DEFINES -DKOS_RING3_LOOPBACK_TEST)
endif()
if(KOS_RING3_LOOPBACK_PAIR_TEST)
    list(APPEND KOS_USER_HELLO_DEFINES -DKOS_RING3_LOOPBACK_PAIR_TEST)
endif()
if(KOS_TCP_SS_TEST)
    list(APPEND KOS_USER_HELLO_DEFINES -DKOS_TCP_SS_TEST)
endif()
if(KOS_RING3_TCP_TEST)
    list(APPEND KOS_USER_HELLO_DEFINES -DKOS_RING3_TCP_TEST)
endif()
if(KOS_RING3_PASSIVE_TEST)
    list(APPEND KOS_USER_HELLO_DEFINES -DKOS_RING3_PASSIVE_TEST)
endif()
option(KOS_RING3_DNS_TEST "Enable the isolated Ring 3 DNS fixture" OFF)
option(KOS_RING3_DNS_SEEDED_TEST "Require authorized hardware seed for private DNS" OFF)
option(KOS_USER_DNS_PRIVATE "Allow explicitly granted Ring 3 apps to query the seeded private resolver" OFF)
if(KOS_USER_DNS_PRIVATE OR KOS_USER_NET_PRIVATE)
    if(KOS_USER_NET_PRIVATE AND KOS_USER_DNS_PRIVATE)
        message(FATAL_ERROR "KOS_USER_NET_PRIVATE defines its own DNS profile")
    endif()
    if(KOS_USER_TCP_LOCAL OR KOS_USER_TCP_E1000 OR KOS_USER_TCP_CLIENT OR KOS_RING3_DNS_TEST OR KOS_RING3_DNS_SEEDED_TEST OR KOS_RING3_TCP_TEST OR KOS_TCP_LWIP_TEST OR KOS_TCP_SERVER_TEST OR KOS_TCP_MAILBOX_TEST)
        message(FATAL_ERROR "KOS_USER_DNS_PRIVATE must not mix with network fixtures")
    endif()
    # Enable the shared DNS implementation and syscall dispatch in every
    # application profile (including the normal browser via KOS_USER_NET_WEB).
    # Retain the private grants and seeded identities; do not compile bundled
    # DNS probe commands.
    target_compile_definitions(kernel_objs PRIVATE KOS_USER_DNS KOS_USER_DNS_PRIVATE
        KOS_RING3_DNS_TEST KOS_RING3_DNS_SEEDED_TEST)
endif()
if(KOS_RING3_DNS_SEEDED_TEST AND NOT KOS_RING3_DNS_TEST)
    message(FATAL_ERROR "KOS_RING3_DNS_SEEDED_TEST requires the isolated DNS fixture")
endif()
if(KOS_RING3_DNS_SEEDED_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_DNS_SEEDED_TEST)
endif()
if((KOS_USER_TCP_LOCAL OR KOS_USER_TCP_E1000 OR KOS_USER_TCP_CLIENT OR KOS_USER_NET_PRIVATE) AND KOS_RING3_DNS_TEST)
    message(FATAL_ERROR "TCP application profiles must not mix with the DNS fixture")
endif()
if(KOS_RING3_DNS_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_DNS_TEST KOS_USER_DNS)
    list(APPEND KOS_USER_HELLO_DEFINES -DKOS_RING3_DNS_TEST)
endif()
if(KOS_RING3_PROCESS_TEST)
    list(APPEND KOS_USER_HELLO_DEFINES -DKOS_RING3_PROCESS_TEST)
endif()
set(KOS_USER_HELLO_ELF "${CMAKE_CURRENT_BINARY_DIR}/hello-user.elf")
set(KOS_USER_CRT "${CMAKE_CURRENT_BINARY_DIR}/user-crt0.o")
set(KOS_USER_HELLO_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/hello-user.o")
set(KOS_USER_MEMTEST_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/user-memtest.o")
set(KOS_USER_FPUTEST_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/user-fputest.o")
set(KOS_USER_SMPBENCH_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/user-smpbench.o")
set(KOS_USER_STRING_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/user-string.o")
set(KOS_USER_EMBED "${CMAKE_CURRENT_BINARY_DIR}/hello-user-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_HELLO_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" ${KOS_USER_HELLO_DEFINES} -c
            "${KOS_ROOT_DIR}/user/hello.c" -o "${KOS_USER_HELLO_OBJECT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/memtest.c" -o "${KOS_USER_MEMTEST_OBJECT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/fputest.c" -o "${KOS_USER_FPUTEST_OBJECT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/smpbench.c" -o "${KOS_USER_SMPBENCH_OBJECT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=gnu11 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_SRC_DIR}/lib/libc/string.c" -o "${KOS_USER_STRING_OBJECT}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_HELLO_ELF}"
            "${KOS_USER_CRT}" "${KOS_USER_HELLO_OBJECT}" "${KOS_USER_MEMTEST_OBJECT}" "${KOS_USER_FPUTEST_OBJECT}"
            "${KOS_USER_SMPBENCH_OBJECT}" "${KOS_USER_STRING_OBJECT}"
    DEPENDS "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/hello.c"
            "${KOS_ROOT_DIR}/user/diagnostic_io.h"
            "${KOS_ROOT_DIR}/user/lshw_report.h" "${KOS_INCLUDE_DIR}/kos/hw_inventory.h"
            "${KOS_INCLUDE_DIR}/kos/hw_inventory_format.h"
            "${KOS_INCLUDE_DIR}/kos/kcurses.h"
            "${KOS_ROOT_DIR}/user/top_panel.inc" "${KOS_INCLUDE_DIR}/lib/libc/keys.h"
            "${KOS_ROOT_DIR}/user/cpu_view.h" "${KOS_INCLUDE_DIR}/kos/sched_stats.h"
            "${KOS_ROOT_DIR}/user/user_i386.ld" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
            "${KOS_INCLUDE_DIR}/kos/user_tcp.h" "${KOS_INCLUDE_DIR}/kos/user_tcp_test.h"
            "${KOS_INCLUDE_DIR}/kos/user_net.h" "${KOS_INCLUDE_DIR}/kos/user_system.h"
            "${KOS_INCLUDE_DIR}/kos/user_dns.h"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h"
            "${KOS_INCLUDE_DIR}/kos/user_tcp_inventory.h"
            "${KOS_ROOT_DIR}/user/memtest.c" "${KOS_ROOT_DIR}/user/fputest.c" "${KOS_ROOT_DIR}/user/smpbench.c"
            "${KOS_SRC_DIR}/lib/libc/string.c"
            "${KOS_INCLUDE_DIR}/lib/libc/string.h" "${KOS_INCLUDE_DIR}/lib/libc/stdint.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/hello_embedded.S.in" "${KOS_USER_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_HELLO_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_EMBED}")
# Existing Ring 3 demo/probes, now launched from a verified disk image.
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin runuser "${KOS_USER_HELLO_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_HELLO_ELF}")
if(KOS_USER_PORTCHECK)
    # Own ELF and surface; unrelated hello applets do not allocate a frame.
    add_library(portcheck_isolated OBJECT
        ${KOS_ROOT_DIR}/user/portcheck.c ${KOS_ROOT_DIR}/user/crt0.S
        ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp ${KOS_SRC_DIR}/lib/libc/string.c)
    target_include_directories(portcheck_isolated PRIVATE ${KOS_INCLUDE_DIR})
    target_compile_options(portcheck_isolated PRIVATE -m32 -march=i386 -O2 -ffreestanding
        -fno-builtin -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
        -Wall -Wextra -Werror)
    set(demo portcheck)
    set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/portcheck.uelf")
    set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/portcheck-user-embedded.S")
    add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
                -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
                $<TARGET_OBJECTS:portcheck_isolated>
        DEPENDS portcheck_isolated $<TARGET_OBJECTS:portcheck_isolated>
                "${KOS_ROOT_DIR}/user/user_i386.ld"
        COMMAND_EXPAND_LISTS VERBATIM)
    configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
    set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
    target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
    list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin portcheck "${KOS_DEMO_ELF}")
    list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_DEMO_ELF}")
endif()

# Dedicated protected traceroute ELF; the embedded copy is an integrity reference.
set(KOS_USER_TRACE_ELF "${CMAKE_CURRENT_BINARY_DIR}/traceroute.uelf")
set(KOS_USER_TRACE_OBJ "${CMAKE_CURRENT_BINARY_DIR}/traceroute-user.o")
set(KOS_USER_TRACE_CRT "${CMAKE_CURRENT_BINARY_DIR}/traceroute-crt0.o")
set(KOS_USER_TRACE_EMBED "${CMAKE_CURRENT_BINARY_DIR}/traceroute-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_TRACE_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_TRACE_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/traceroute.c" -o "${KOS_USER_TRACE_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_TRACE_ELF}"
            "${KOS_USER_TRACE_CRT}" "${KOS_USER_TRACE_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/traceroute.c" "${KOS_ROOT_DIR}/user/diagnostic_io.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_net.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/traceroute_embedded.S.in" "${KOS_USER_TRACE_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_TRACE_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_TRACE_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_TRACE_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin traceroute "${KOS_USER_TRACE_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_TRACE_ELF}")

# Dedicated protected ipinfo ELF (#444, kernel/docs/ipinfo-tls.md): the
# bundled Mbed TLS for RDAP, built freestanding from the pinned archive in
# kernel/vendor/mbedtls, and Mozilla's root store of kernel/vendor/mozilla-nss as KCA2.
# Both are checked against their SHA-256 here; nothing is downloaded.
set(KOS_TLS_DIR "${CMAKE_CURRENT_BINARY_DIR}/kostls")
set(KOS_TLS_ARCHIVE "${KOS_ROOT_DIR}/vendor/mbedtls/mbedtls-4.1.2.tar.bz2")
set(KOS_TLS_LIB "${KOS_TLS_DIR}/libkostls.a")
execute_process(COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py" --print-flags "${KOS_TLS_DIR}"
                        --cc "${CMAKE_C_COMPILER}"
                OUTPUT_VARIABLE KOS_TLS_CFLAGS OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
add_custom_command(OUTPUT "${KOS_TLS_LIB}"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py" "${KOS_TLS_ARCHIVE}" "${KOS_TLS_DIR}"
            --cc "${CMAKE_C_COMPILER}"
    DEPENDS "${KOS_TLS_ARCHIVE}" "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py"
            "${KOS_ROOT_DIR}/user/web_tls_config.h" "${KOS_ROOT_DIR}/user/web_tls_psa_config.h"
            "${KOS_ROOT_DIR}/user/tls_libc/string.h" "${KOS_ROOT_DIR}/user/tls_libc/stdlib.h"
            "${KOS_ROOT_DIR}/user/tls_libc/stdio.h" "${KOS_ROOT_DIR}/user/tls_libc/limits.h"
    COMMENT "Building the bundled Mbed TLS (freestanding i386)"
    VERBATIM)
# The web server's TLS 1.3 server profile (#619, kernel/docs/webserver-tls.md):
# the same pinned archive in a library of its own, so the client profile
# above (ipinfo, the browser) keeps the server role compiled out
set(KOS_TLS_SERVER_DIR "${CMAKE_CURRENT_BINARY_DIR}/kostls-server")
set(KOS_TLS_SERVER_LIB "${KOS_TLS_SERVER_DIR}/libkostls.a")
execute_process(COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py" --print-flags "${KOS_TLS_SERVER_DIR}"
                        --profile server --cc "${CMAKE_C_COMPILER}"
                OUTPUT_VARIABLE KOS_TLS_SERVER_CFLAGS OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
add_custom_command(OUTPUT "${KOS_TLS_SERVER_LIB}"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py" "${KOS_TLS_ARCHIVE}" "${KOS_TLS_SERVER_DIR}"
            --profile server --cc "${CMAKE_C_COMPILER}"
    DEPENDS "${KOS_TLS_ARCHIVE}" "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py"
            "${KOS_ROOT_DIR}/user/web_tls_server_config.h" "${KOS_ROOT_DIR}/user/web_tls_psa_config.h"
            "${KOS_ROOT_DIR}/user/tls_libc/string.h" "${KOS_ROOT_DIR}/user/tls_libc/stdlib.h"
            "${KOS_ROOT_DIR}/user/tls_libc/stdio.h" "${KOS_ROOT_DIR}/user/tls_libc/limits.h"
    COMMENT "Building the bundled Mbed TLS, server profile (freestanding i386)"
    VERBATIM)
set(KOS_USER_CA_KCA "${CMAKE_CURRENT_BINARY_DIR}/ipinfo-roots.kca")
set(KOS_USER_CA_SOURCE "${KOS_ROOT_DIR}/vendor/mozilla-nss/certdata.txt")
add_custom_command(OUTPUT "${KOS_USER_CA_KCA}"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/mozilla_roots.py" "${KOS_USER_CA_SOURCE}" "${KOS_USER_CA_KCA}"
    DEPENDS "${KOS_USER_CA_SOURCE}" "${KOS_ROOT_DIR}/../tools/mozilla_roots.py"
    COMMENT "Converting Mozilla's pinned root store to KCA2"
    VERBATIM)
set(KOS_USER_IPINFO_ELF "${CMAKE_CURRENT_BINARY_DIR}/ipinfo.uelf")
set(KOS_USER_IPINFO_OBJ_DIR "${CMAKE_CURRENT_BINARY_DIR}/ipinfo-obj")
set(KOS_USER_IPINFO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/ipinfo-embedded.S")
set(KOS_USER_IPINFO_ROOTS_S "${CMAKE_CURRENT_BINARY_DIR}/ipinfo-roots.S")
file(WRITE "${KOS_USER_IPINFO_ROOTS_S}"
    ".section .rodata\n.balign 4\n.global kos_ipinfo_roots, kos_ipinfo_roots_end\n"
    "kos_ipinfo_roots:\n    .incbin \"${KOS_USER_CA_KCA}\"\nkos_ipinfo_roots_end:\n"
    ".section .note.GNU-stack,\"\",@progbits\n")
# Its own sources, then KOs's TLS adapter of #166, compiled as Mbed TLS is
set(KOS_USER_IPINFO_SOURCES ipinfo.c ipinfo_screen.c ipinfo_view.c ipinfo_rdap.c rdap_json.c cert_report.c tls_compiler_rt.c
    web_tls.c web_tls_entropy.c web_tls_libc.c web_entropy.c web_runtime.c web_utc.c web_utf8.c)
set(KOS_USER_IPINFO_OBJS)
set(KOS_USER_IPINFO_DEPS)
foreach(src IN LISTS KOS_USER_IPINFO_SOURCES)
    list(APPEND KOS_USER_IPINFO_DEPS "${KOS_ROOT_DIR}/user/${src}")
endforeach()
file(GLOB KOS_USER_IPINFO_HEADERS "${KOS_ROOT_DIR}/user/ipinfo*.h" "${KOS_ROOT_DIR}/user/rdap*.h" "${KOS_ROOT_DIR}/user/cert_report.h"
     "${KOS_ROOT_DIR}/user/web_tls*.h" "${KOS_ROOT_DIR}/user/web_utc.h" "${KOS_ROOT_DIR}/user/web_runtime.h")
foreach(src IN LISTS KOS_USER_IPINFO_SOURCES)
    get_filename_component(stem "${src}" NAME_WE)
    set(obj "${KOS_USER_IPINFO_OBJ_DIR}/${stem}.o")
    add_custom_command(OUTPUT "${obj}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${KOS_USER_IPINFO_OBJ_DIR}"
        COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" ${KOS_TLS_CFLAGS} -O2 -Wall -Wextra -Werror
                -I "${KOS_INCLUDE_DIR}" -I "${KOS_ROOT_DIR}/user" -c "${KOS_ROOT_DIR}/user/${src}" -o "${obj}"
        DEPENDS "${KOS_ROOT_DIR}/user/${src}" ${KOS_USER_IPINFO_HEADERS} "${KOS_TLS_LIB}"
                "${KOS_INCLUDE_DIR}/kos/user_ipinfo.h" "${KOS_INCLUDE_DIR}/kos/user_tcp.h"
                "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_ROOT_DIR}/user/diagnostic_io.h"
        VERBATIM)
    list(APPEND KOS_USER_IPINFO_OBJS "${obj}")
endforeach()
add_custom_command(OUTPUT "${KOS_USER_IPINFO_ELF}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${KOS_USER_IPINFO_OBJ_DIR}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_IPINFO_OBJ_DIR}/crt0.o"
    COMMAND "${CMAKE_C_COMPILER}" -m32 -c "${KOS_USER_IPINFO_ROOTS_S}" -o "${KOS_USER_IPINFO_OBJ_DIR}/roots.o"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=gnu11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables -ffunction-sections
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c "${KOS_SRC_DIR}/lib/libc/string.c"
            -o "${KOS_USER_IPINFO_OBJ_DIR}/string.o"
    # The report window's text (ipinfo_screen.c)
    COMMAND ${CMAKE_CXX_COMPILER_LAUNCHER} "${CMAKE_CXX_COMPILER}" -m32 -march=i386 -O2 -ffreestanding -fno-exceptions
            -fno-rtti -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables -Wall -Wextra -Werror
            -I "${KOS_INCLUDE_DIR}" -c "${KOS_SRC_DIR}/graphics/font8x8_basic.cpp" -o "${KOS_USER_IPINFO_OBJ_DIR}/font8x8.o"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 --gc-sections -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_IPINFO_ELF}"
            "${KOS_USER_IPINFO_OBJ_DIR}/crt0.o" ${KOS_USER_IPINFO_OBJS} "${KOS_USER_IPINFO_OBJ_DIR}/string.o"
            "${KOS_USER_IPINFO_OBJ_DIR}/font8x8.o"
            "${KOS_USER_IPINFO_OBJ_DIR}/roots.o" --start-group "${KOS_TLS_LIB}" --end-group
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py" --check-elf "${KOS_USER_IPINFO_ELF}" "${KOS_TLS_DIR}"
    DEPENDS ${KOS_USER_IPINFO_OBJS} "${KOS_TLS_LIB}" "${KOS_USER_CA_KCA}" "${KOS_USER_IPINFO_ROOTS_S}"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld" "${KOS_SRC_DIR}/lib/libc/string.c"
            "${KOS_SRC_DIR}/graphics/font8x8_basic.cpp"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/ipinfo_embedded.S.in" "${KOS_USER_IPINFO_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_IPINFO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_IPINFO_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_IPINFO_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin ipinfo "${KOS_USER_IPINFO_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_IPINFO_ELF}")

# Dedicated protected kcurses ELF; the embedded copy is an integrity reference.
set(KOS_USER_KCURSES_ELF "${CMAKE_CURRENT_BINARY_DIR}/kcurses.uelf")
set(KOS_USER_KCURSES_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kcurses-user.o")
set(KOS_USER_KCURSES_CRT "${CMAKE_CURRENT_BINARY_DIR}/kcurses-crt0.o")
set(KOS_USER_KCURSES_EMBED "${CMAKE_CURRENT_BINARY_DIR}/kcurses-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_KCURSES_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_KCURSES_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/kcurses_demo.c" -o "${KOS_USER_KCURSES_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_KCURSES_ELF}"
            "${KOS_USER_KCURSES_CRT}" "${KOS_USER_KCURSES_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/kcurses_demo.c" "${KOS_INCLUDE_DIR}/kos/kcurses.h" "${KOS_INCLUDE_DIR}/lib/libc/keys.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/kcurses_embedded.S.in" "${KOS_USER_KCURSES_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_KCURSES_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_KCURSES_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_KCURSES_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin kcurses "${KOS_USER_KCURSES_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_KCURSES_ELF}")

# Dedicated protected run-kcc-user ELF; the embedded copy is an integrity reference.
set(KOS_USER_RUN_KCC_ELF "${CMAKE_CURRENT_BINARY_DIR}/run-kcc-user.uelf")
set(KOS_USER_RUN_KCC_OBJ "${CMAKE_CURRENT_BINARY_DIR}/run-kcc-user-user.o")
set(KOS_USER_RUN_KCC_CRT "${CMAKE_CURRENT_BINARY_DIR}/run-kcc-user-crt0.o")
set(KOS_USER_RUN_KCC_EMBED "${CMAKE_CURRENT_BINARY_DIR}/run-kcc-user-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_RUN_KCC_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_RUN_KCC_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/run_kcc_user.c" -o "${KOS_USER_RUN_KCC_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_RUN_KCC_ELF}"
            "${KOS_USER_RUN_KCC_CRT}" "${KOS_USER_RUN_KCC_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/run_kcc_user.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/lib/libc/keys.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/run_kcc_embedded.S.in" "${KOS_USER_RUN_KCC_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_RUN_KCC_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_RUN_KCC_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_RUN_KCC_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin run-kcc-user "${KOS_USER_RUN_KCC_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_RUN_KCC_ELF}")

# Dedicated protected ps ELF; the embedded copy is an integrity reference.
set(KOS_USER_PS_ELF "${CMAKE_CURRENT_BINARY_DIR}/ps.uelf")
set(KOS_USER_PS_OBJ "${CMAKE_CURRENT_BINARY_DIR}/ps-user.o")
set(KOS_USER_PS_CRT "${CMAKE_CURRENT_BINARY_DIR}/ps-crt0.o")
set(KOS_USER_PS_EMBED "${CMAKE_CURRENT_BINARY_DIR}/ps-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_PS_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_PS_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_PROCESS_LIST_THREADS=0 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/process_list.c" -o "${KOS_USER_PS_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_PS_ELF}"
            "${KOS_USER_PS_CRT}" "${KOS_USER_PS_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/process_list.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_ROOT_DIR}/user/process_list_format.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/ps_embedded.S.in" "${KOS_USER_PS_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_PS_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_PS_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_PS_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin ps "${KOS_USER_PS_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_PS_ELF}")

# Dedicated protected threads ELF; the embedded copy is an integrity reference.
set(KOS_USER_THREADS_ELF "${CMAKE_CURRENT_BINARY_DIR}/threads.uelf")
set(KOS_USER_THREADS_OBJ "${CMAKE_CURRENT_BINARY_DIR}/threads-user.o")
set(KOS_USER_THREADS_CRT "${CMAKE_CURRENT_BINARY_DIR}/threads-crt0.o")
set(KOS_USER_THREADS_EMBED "${CMAKE_CURRENT_BINARY_DIR}/threads-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_THREADS_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_THREADS_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_PROCESS_LIST_THREADS=1 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/process_list.c" -o "${KOS_USER_THREADS_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_THREADS_ELF}"
            "${KOS_USER_THREADS_CRT}" "${KOS_USER_THREADS_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/process_list.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_ROOT_DIR}/user/process_list_format.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/threads_embedded.S.in" "${KOS_USER_THREADS_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_THREADS_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_THREADS_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_THREADS_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin threads "${KOS_USER_THREADS_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_THREADS_ELF}")

# Dedicated protected kill ELF; the embedded copy is an integrity reference.
set(KOS_USER_KILL_ELF "${CMAKE_CURRENT_BINARY_DIR}/kill.uelf")
set(KOS_USER_KILL_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kill-user.o")
set(KOS_USER_KILL_CRT "${CMAKE_CURRENT_BINARY_DIR}/kill-crt0.o")
set(KOS_USER_KILL_EMBED "${CMAKE_CURRENT_BINARY_DIR}/kill-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_KILL_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_KILL_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_PROCESS_CONTROL_OP=1 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/process_control.c" -o "${KOS_USER_KILL_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_KILL_ELF}"
            "${KOS_USER_KILL_CRT}" "${KOS_USER_KILL_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/process_control.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/process_control.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/kill_embedded.S.in" "${KOS_USER_KILL_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_KILL_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_KILL_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_KILL_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin kill "${KOS_USER_KILL_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_KILL_ELF}")

# Dedicated protected suspend ELF; the embedded copy is an integrity reference.
set(KOS_USER_SUSPEND_ELF "${CMAKE_CURRENT_BINARY_DIR}/suspend.uelf")
set(KOS_USER_SUSPEND_OBJ "${CMAKE_CURRENT_BINARY_DIR}/suspend-user.o")
set(KOS_USER_SUSPEND_CRT "${CMAKE_CURRENT_BINARY_DIR}/suspend-crt0.o")
set(KOS_USER_SUSPEND_EMBED "${CMAKE_CURRENT_BINARY_DIR}/suspend-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_SUSPEND_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_SUSPEND_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_PROCESS_CONTROL_OP=2 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/process_control.c" -o "${KOS_USER_SUSPEND_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_SUSPEND_ELF}"
            "${KOS_USER_SUSPEND_CRT}" "${KOS_USER_SUSPEND_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/process_control.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/process_control.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/suspend_embedded.S.in" "${KOS_USER_SUSPEND_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_SUSPEND_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_SUSPEND_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_SUSPEND_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin suspend "${KOS_USER_SUSPEND_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_SUSPEND_ELF}")

# Dedicated protected resume ELF; the embedded copy is an integrity reference.
set(KOS_USER_RESUME_ELF "${CMAKE_CURRENT_BINARY_DIR}/resume.uelf")
set(KOS_USER_RESUME_OBJ "${CMAKE_CURRENT_BINARY_DIR}/resume-user.o")
set(KOS_USER_RESUME_CRT "${CMAKE_CURRENT_BINARY_DIR}/resume-crt0.o")
set(KOS_USER_RESUME_EMBED "${CMAKE_CURRENT_BINARY_DIR}/resume-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_RESUME_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_RESUME_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_PROCESS_CONTROL_OP=3 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/process_control.c" -o "${KOS_USER_RESUME_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_RESUME_ELF}"
            "${KOS_USER_RESUME_CRT}" "${KOS_USER_RESUME_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/process_control.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/process_control.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/resume_embedded.S.in" "${KOS_USER_RESUME_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_RESUME_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_RESUME_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_RESUME_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin resume "${KOS_USER_RESUME_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_RESUME_ELF}")

# Dedicated protected sleep ELF; the embedded copy is an integrity reference.
set(KOS_USER_SLEEP_ELF "${CMAKE_CURRENT_BINARY_DIR}/sleep.uelf")
set(KOS_USER_SLEEP_OBJ "${CMAKE_CURRENT_BINARY_DIR}/sleep-user.o")
set(KOS_USER_SLEEP_CRT "${CMAKE_CURRENT_BINARY_DIR}/sleep-crt0.o")
set(KOS_USER_SLEEP_EMBED "${CMAKE_CURRENT_BINARY_DIR}/sleep-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_SLEEP_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_SLEEP_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_YIELD_COMMAND=0 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/sleep_yield.c" -o "${KOS_USER_SLEEP_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_SLEEP_ELF}"
            "${KOS_USER_SLEEP_CRT}" "${KOS_USER_SLEEP_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/sleep_yield.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/sleep_command.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/sleep_embedded.S.in" "${KOS_USER_SLEEP_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_SLEEP_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_SLEEP_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_SLEEP_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin sleep "${KOS_USER_SLEEP_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_SLEEP_ELF}")

# Dedicated protected yield ELF; the embedded copy is an integrity reference.
set(KOS_USER_YIELD_ELF "${CMAKE_CURRENT_BINARY_DIR}/yield.uelf")
set(KOS_USER_YIELD_OBJ "${CMAKE_CURRENT_BINARY_DIR}/yield-user.o")
set(KOS_USER_YIELD_CRT "${CMAKE_CURRENT_BINARY_DIR}/yield-crt0.o")
set(KOS_USER_YIELD_EMBED "${CMAKE_CURRENT_BINARY_DIR}/yield-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_YIELD_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_YIELD_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_YIELD_COMMAND=1 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/sleep_yield.c" -o "${KOS_USER_YIELD_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_YIELD_ELF}"
            "${KOS_USER_YIELD_CRT}" "${KOS_USER_YIELD_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/sleep_yield.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/sleep_command.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/yield_embedded.S.in" "${KOS_USER_YIELD_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_YIELD_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_YIELD_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_YIELD_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin yield "${KOS_USER_YIELD_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_YIELD_ELF}")

# Dedicated protected netstats ELF; the embedded copy is an integrity reference.
set(KOS_USER_NETSTATS_ELF "${CMAKE_CURRENT_BINARY_DIR}/netstats.uelf")
set(KOS_USER_NETSTATS_OBJ "${CMAKE_CURRENT_BINARY_DIR}/netstats-user.o")
set(KOS_USER_NETSTATS_CRT "${CMAKE_CURRENT_BINARY_DIR}/netstats-crt0.o")
set(KOS_USER_NETSTATS_EMBED "${CMAKE_CURRENT_BINARY_DIR}/netstats-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_NETSTATS_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_NETSTATS_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_RXSNAP_COMMAND=0 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/net_diag.c" -o "${KOS_USER_NETSTATS_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_NETSTATS_ELF}"
            "${KOS_USER_NETSTATS_CRT}" "${KOS_USER_NETSTATS_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/net_diag.c" "${KOS_ROOT_DIR}/user/net_diag_format.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/e1000_stats.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/netstats_embedded.S.in" "${KOS_USER_NETSTATS_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_NETSTATS_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_NETSTATS_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_NETSTATS_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin netstats "${KOS_USER_NETSTATS_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_NETSTATS_ELF}")

# Dedicated protected rxsnap ELF; the embedded copy is an integrity reference.
set(KOS_USER_RXSNAP_ELF "${CMAKE_CURRENT_BINARY_DIR}/rxsnap.uelf")
set(KOS_USER_RXSNAP_OBJ "${CMAKE_CURRENT_BINARY_DIR}/rxsnap-user.o")
set(KOS_USER_RXSNAP_CRT "${CMAKE_CURRENT_BINARY_DIR}/rxsnap-crt0.o")
set(KOS_USER_RXSNAP_EMBED "${CMAKE_CURRENT_BINARY_DIR}/rxsnap-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_RXSNAP_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_RXSNAP_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -DKOS_RXSNAP_COMMAND=1 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/net_diag.c" -o "${KOS_USER_RXSNAP_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_RXSNAP_ELF}"
            "${KOS_USER_RXSNAP_CRT}" "${KOS_USER_RXSNAP_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/net_diag.c" "${KOS_ROOT_DIR}/user/net_diag_format.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/e1000_stats.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/rxsnap_embedded.S.in" "${KOS_USER_RXSNAP_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_RXSNAP_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_RXSNAP_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_RXSNAP_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin rxsnap "${KOS_USER_RXSNAP_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_RXSNAP_ELF}")

# Dedicated protected cpustat ELF; the embedded copy is an integrity reference.
set(KOS_USER_CPUSTAT_ELF "${CMAKE_CURRENT_BINARY_DIR}/cpustat.uelf")
set(KOS_USER_CPUSTAT_OBJ "${CMAKE_CURRENT_BINARY_DIR}/cpustat-user.o")
set(KOS_USER_CPUSTAT_CRT "${CMAKE_CURRENT_BINARY_DIR}/cpustat-crt0.o")
set(KOS_USER_CPUSTAT_EMBED "${CMAKE_CURRENT_BINARY_DIR}/cpustat-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_CPUSTAT_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_CPUSTAT_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/cpustat.c" -o "${KOS_USER_CPUSTAT_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_CPUSTAT_ELF}"
            "${KOS_USER_CPUSTAT_CRT}" "${KOS_USER_CPUSTAT_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/cpustat.c" "${KOS_INCLUDE_DIR}/kos/cpustat_format.h" "${KOS_INCLUDE_DIR}/kos/cpustat_command.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/cpu_sample.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/cpustat_embedded.S.in" "${KOS_USER_CPUSTAT_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_CPUSTAT_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_CPUSTAT_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_CPUSTAT_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin cpustat "${KOS_USER_CPUSTAT_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_CPUSTAT_ELF}")

# Dedicated protected cpuload ELF; the embedded copy is an integrity reference.
set(KOS_USER_CPULOAD_ELF "${CMAKE_CURRENT_BINARY_DIR}/cpuload.uelf")
set(KOS_USER_CPULOAD_OBJ "${CMAKE_CURRENT_BINARY_DIR}/cpuload-user.o")
set(KOS_USER_CPULOAD_CRT "${CMAKE_CURRENT_BINARY_DIR}/cpuload-crt0.o")
set(KOS_USER_CPULOAD_EMBED "${CMAKE_CURRENT_BINARY_DIR}/cpuload-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_CPULOAD_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_CPULOAD_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/cpuload.c" -o "${KOS_USER_CPULOAD_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_CPULOAD_ELF}"
            "${KOS_USER_CPULOAD_CRT}" "${KOS_USER_CPULOAD_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/cpuload.c" "${KOS_INCLUDE_DIR}/kos/cpuload_command.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/cpu_sample.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/cpuload_embedded.S.in" "${KOS_USER_CPULOAD_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_CPULOAD_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_CPULOAD_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_CPULOAD_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin cpuload "${KOS_USER_CPULOAD_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_CPULOAD_ELF}")

# Dedicated protected cpuquota ELF; the embedded copy is an integrity reference.
set(KOS_USER_CPUQUOTA_ELF "${CMAKE_CURRENT_BINARY_DIR}/cpuquota.uelf")
set(KOS_USER_CPUQUOTA_OBJ "${CMAKE_CURRENT_BINARY_DIR}/cpuquota-user.o")
set(KOS_USER_CPUQUOTA_CRT "${CMAKE_CURRENT_BINARY_DIR}/cpuquota-crt0.o")
set(KOS_USER_CPUQUOTA_EMBED "${CMAKE_CURRENT_BINARY_DIR}/cpuquota-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_CPUQUOTA_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_CPUQUOTA_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -DKOS_CPU_ADAPT=0 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/cpu_admin.c" -o "${KOS_USER_CPUQUOTA_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_CPUQUOTA_ELF}"
            "${KOS_USER_CPUQUOTA_CRT}" "${KOS_USER_CPUQUOTA_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/cpu_admin.c" "${KOS_INCLUDE_DIR}/kos/cpu_admin_command.h" "${KOS_INCLUDE_DIR}/kos/cpustat_command.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/cpu_sample.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/cpuquota_embedded.S.in" "${KOS_USER_CPUQUOTA_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_CPUQUOTA_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_CPUQUOTA_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_CPUQUOTA_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin cpuquota "${KOS_USER_CPUQUOTA_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_CPUQUOTA_ELF}")

# Dedicated protected cpuadapt ELF; the embedded copy is an integrity reference.
set(KOS_USER_CPUADAPT_ELF "${CMAKE_CURRENT_BINARY_DIR}/cpuadapt.uelf")
set(KOS_USER_CPUADAPT_OBJ "${CMAKE_CURRENT_BINARY_DIR}/cpuadapt-user.o")
set(KOS_USER_CPUADAPT_CRT "${CMAKE_CURRENT_BINARY_DIR}/cpuadapt-crt0.o")
set(KOS_USER_CPUADAPT_EMBED "${CMAKE_CURRENT_BINARY_DIR}/cpuadapt-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_CPUADAPT_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_CPUADAPT_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -DKOS_CPU_ADAPT=1 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/cpu_admin.c" -o "${KOS_USER_CPUADAPT_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_CPUADAPT_ELF}"
            "${KOS_USER_CPUADAPT_CRT}" "${KOS_USER_CPUADAPT_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/cpu_admin.c" "${KOS_INCLUDE_DIR}/kos/cpu_admin_command.h" "${KOS_INCLUDE_DIR}/kos/cpustat_command.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/cpu_sample.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/cpuadapt_embedded.S.in" "${KOS_USER_CPUADAPT_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_CPUADAPT_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_CPUADAPT_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_CPUADAPT_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin cpuadapt "${KOS_USER_CPUADAPT_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_CPUADAPT_ELF}")

# Read-only CPU model and reference self-checks run entirely in Ring 3.
set(KOS_USER_CPUMODEL_ELF "${CMAKE_CURRENT_BINARY_DIR}/cpumodel.uelf")
set(KOS_USER_CPUMODEL_EMBED "${CMAKE_CURRENT_BINARY_DIR}/cpumodel-embedded.S")
set(KOS_MODEL_PARTS cpu_model cpu_model_check cpu_model_file cpu_model_file_check)
set(KOS_MODEL_OBJECTS)
set(KOS_MODEL_COMMANDS)
set(KOS_MODEL_DEPS)
foreach(part IN LISTS KOS_MODEL_PARTS)
    list(APPEND KOS_MODEL_OBJECTS "${CMAKE_CURRENT_BINARY_DIR}/cpumodel-${part}.o")
    list(APPEND KOS_MODEL_DEPS "${KOS_SRC_DIR}/process/${part}.cpp" "${KOS_INCLUDE_DIR}/process/${part}.hpp")
    list(APPEND KOS_MODEL_COMMANDS COMMAND ${CMAKE_CXX_COMPILER_LAUNCHER} "${CMAKE_CXX_COMPILER}" -m32 -march=i386 -std=c++17 -O2 -ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-asynchronous-unwind-tables -I "${KOS_INCLUDE_DIR}" -c "${KOS_SRC_DIR}/process/${part}.cpp" -o "${CMAKE_CURRENT_BINARY_DIR}/cpumodel-${part}.o")
endforeach()
add_custom_command(OUTPUT "${KOS_USER_CPUMODEL_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c "${KOS_ROOT_DIR}/user/crt0.S" -o "${CMAKE_CURRENT_BINARY_DIR}/cpumodel-crt0.o"
    COMMAND ${CMAKE_CXX_COMPILER_LAUNCHER} "${CMAKE_CXX_COMPILER}" -m32 -march=i386 -std=c++17 -O2 -ffreestanding -fno-builtin -fno-pie -fno-pic -fno-stack-protector -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-asynchronous-unwind-tables -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c "${KOS_ROOT_DIR}/user/cpumodel.cpp" -o "${CMAKE_CURRENT_BINARY_DIR}/cpumodel-user.o"
    ${KOS_MODEL_COMMANDS}
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_CPUMODEL_ELF}" "${CMAKE_CURRENT_BINARY_DIR}/cpumodel-crt0.o" "${CMAKE_CURRENT_BINARY_DIR}/cpumodel-user.o" ${KOS_MODEL_OBJECTS}
    DEPENDS "${KOS_ROOT_DIR}/user/cpumodel.cpp" "${KOS_ROOT_DIR}/user/cpumodel_file_retry.hpp" "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld" "${KOS_INCLUDE_DIR}/kos/cpu_sample.h" "${KOS_INCLUDE_DIR}/kos/cpustat_format.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/process/cpu_model_testdata.hpp" "${KOS_INCLUDE_DIR}/process/cpu_telemetry.hpp" ${KOS_MODEL_DEPS}
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/cpumodel_embedded.S.in" "${KOS_USER_CPUMODEL_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_CPUMODEL_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_CPUMODEL_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_CPUMODEL_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin cpumodel "${KOS_USER_CPUMODEL_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_CPUMODEL_ELF}")

# Dedicated protected help ELF; the embedded copy is an integrity reference.
set(KOS_USER_HELP_ELF "${CMAKE_CURRENT_BINARY_DIR}/help.uelf")
set(KOS_USER_HELP_OBJ "${CMAKE_CURRENT_BINARY_DIR}/help-user.o")
set(KOS_USER_HELP_CRT "${CMAKE_CURRENT_BINARY_DIR}/help-crt0.o")
set(KOS_USER_HELP_EMBED "${CMAKE_CURRENT_BINARY_DIR}/help-embedded.S")
add_custom_command(OUTPUT "${KOS_USER_HELP_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_HELP_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O2 -ffreestanding
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/help.c" -o "${KOS_USER_HELP_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_HELP_ELF}"
            "${KOS_USER_HELP_CRT}" "${KOS_USER_HELP_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/user/help.c" "${KOS_ROOT_DIR}/user/help_browser.inc" "${KOS_ROOT_DIR}/user/help_catalog.inc" "${KOS_INCLUDE_DIR}/kos/help_status.h" "${KOS_INCLUDE_DIR}/kos/kcurses.h" "${KOS_INCLUDE_DIR}/lib/libc/keys.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_INCLUDE_DIR}/kos/user_process_monitor.h" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/help_embedded.S.in" "${KOS_USER_HELP_EMBED}" @ONLY)
set_source_files_properties("${KOS_USER_HELP_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_HELP_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_USER_HELP_EMBED}")
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin help "${KOS_USER_HELP_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_USER_HELP_ELF}")

# Compile the same KCC frontend against Ring 3 stubs, never the legacy table.
set(KOS_KCC_USER_ELF "${CMAKE_CURRENT_BINARY_DIR}/kcc-user.elf")
set(KOS_KCC_USER_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kcc-user.o")
set(KOS_KCC_USER_CRT "${CMAKE_CURRENT_BINARY_DIR}/kcc-user-crt0.o")
set(KOS_KCC_USER_EMBED "${CMAKE_CURRENT_BINARY_DIR}/kcc-user-embedded.S")
set(KOS_KCC_USER_FILES_OBJ "${CMAKE_CURRENT_BINARY_DIR}/kcc-user-files.o")
# kcc-user carries its runtime (kcc_urt.c), the <kos/...> headers and the
# libgfx3d sources (kcc_urt_files.S lists them)
set(KOS_KCC_USER_CARRIED
    "${KOS_ROOT_DIR}/application/kcc_urt.c" "${KOS_INCLUDE_DIR}/kos/user_syscall.h" "${KOS_INCLUDE_DIR}/kos/e1000_stats.h" "${KOS_INCLUDE_DIR}/kos/cpu_sample.h"
    "${KOS_INCLUDE_DIR}/kos/hw_inventory.h" "${KOS_INCLUDE_DIR}/kos/gfx.h" "${KOS_INCLUDE_DIR}/kos/audio.h" "${KOS_INCLUDE_DIR}/kos/gfx3d.h"
    "${KOS_ROOT_DIR}/libgfx3d/raster.c" "${KOS_ROOT_DIR}/libgfx3d/context.c" "${KOS_ROOT_DIR}/libgfx3d/math.c"
    "${KOS_ROOT_DIR}/libgfx3d/draw.c" "${KOS_ROOT_DIR}/libgfx3d/backend.c"
    "${KOS_ROOT_DIR}/libgfx3d/g3d_internal.h" "${KOS_ROOT_DIR}/libgfx3d/g3d_device.h"
    "${KOS_ROOT_DIR}/libgfx3d/g3d_user.h" "${KOS_ROOT_DIR}/libgfx3d/user_device.c")
add_custom_command(OUTPUT "${KOS_KCC_USER_ELF}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_KCC_USER_CRT}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O1 -ffreestanding -fno-builtin
            -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
            -DKOS_KCC_USER_COMPILER -I "${KOS_INCLUDE_DIR}" -c
            "${KOS_ROOT_DIR}/application/kcc.c" -o "${KOS_KCC_USER_OBJ}"
    COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 "-Wa,-I${KOS_ROOT_DIR}" -c
            "${KOS_ROOT_DIR}/application/kcc_urt_files.S" -o "${KOS_KCC_USER_FILES_OBJ}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_KCC_USER_ELF}"
            "${KOS_KCC_USER_CRT}" "${KOS_KCC_USER_OBJ}" "${KOS_KCC_USER_FILES_OBJ}"
    DEPENDS "${KOS_ROOT_DIR}/application/kcc.c" "${KOS_ROOT_DIR}/user/kcc_io.h"
            "${KOS_ROOT_DIR}/user/crt0.S" "${KOS_ROOT_DIR}/user/user_i386.ld"
            "${KOS_ROOT_DIR}/application/kcc_urt_files.S" ${KOS_KCC_USER_CARRIED}
    VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/kcc_embedded.S.in" "${KOS_KCC_USER_EMBED}" @ONLY)
set_source_files_properties("${KOS_KCC_USER_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_KCC_USER_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_KCC_USER_EMBED}")
# The same protected compiler carries the runtime and SDK. The embedded
# copy is an immutable reference only; execution reads /bin/kcc-user.uelf.
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin kcc-user "${KOS_KCC_USER_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_KCC_USER_ELF}")

option(KOS_RING3_MEDIA_TEST "Build the isolated graphics and PCM QEMU probe" OFF)
if(KOS_RING3_MEDIA_TEST)
    target_compile_definitions(kernel_objs PRIVATE KOS_RING3_MEDIA_TEST)
    target_include_directories(kernel_objs PRIVATE "${KOS_ROOT_DIR}/../tools/tests")
    set(KOS_USER_MEDIA_ELF "${CMAKE_CURRENT_BINARY_DIR}/media-user.elf")
    set(KOS_USER_MEDIA_OBJ "${CMAKE_CURRENT_BINARY_DIR}/media-user.o")
    set(KOS_USER_MEDIA_CRT "${CMAKE_CURRENT_BINARY_DIR}/media-crt0.o")
    set(KOS_USER_MEDIA_EMBED "${CMAKE_CURRENT_BINARY_DIR}/media-user-embedded.S")
    add_custom_command(OUTPUT "${KOS_USER_MEDIA_ELF}"
        COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -I "${KOS_INCLUDE_DIR}" -c
                "${KOS_ROOT_DIR}/user/crt0.S" -o "${KOS_USER_MEDIA_CRT}"
        COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" -m32 -march=i386 -std=c11 -O1 -ffreestanding
                -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables
                -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -c
                "${KOS_ROOT_DIR}/user/media_probe.c" -o "${KOS_USER_MEDIA_OBJ}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
                -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_USER_MEDIA_ELF}"
                "${KOS_USER_MEDIA_CRT}" "${KOS_USER_MEDIA_OBJ}"
        DEPENDS "${KOS_ROOT_DIR}/user/media_probe.c" "${KOS_ROOT_DIR}/user/crt0.S"
                "${KOS_ROOT_DIR}/user/user_i386.ld" "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
                "${KOS_INCLUDE_DIR}/kos/user_media.h" "${KOS_INCLUDE_DIR}/kos/gfx.h"
                "${KOS_INCLUDE_DIR}/kos/audio.h"
        VERBATIM)
    configure_file("${KOS_ROOT_DIR}/user/media_embedded.S.in" "${KOS_USER_MEDIA_EMBED}" @ONLY)
    set_source_files_properties("${KOS_USER_MEDIA_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_USER_MEDIA_ELF}")
    target_sources(kernel_objs PRIVATE "${KOS_USER_MEDIA_EMBED}")
endif()

# Link kernel using ld and the provided linker script
set(KERNEL_BIN ${CMAKE_BINARY_DIR}/mykernel.bin)

if(KOS_CI_PREBUILT_PROFILE)
    add_custom_target(kernel_bin)
else()
add_custom_command(
    OUTPUT ${KERNEL_BIN}
    # libgfx3d is linked in too: the syscall table offers it to programs that
    # cannot link it themselves (kcc programs)
    COMMAND ld -m${KOS_ARCH_LD_EMULATION} -T ${KOS_ARCH_LDSCRIPT} -o ${KERNEL_BIN} $<TARGET_OBJECTS:kernel_objs> $<TARGET_OBJECTS:gfx3d>
    # Depend on the object files themselves (not only the target) so the
    # kernel is relinked whenever any source file is recompiled.
    DEPENDS kernel_objs $<TARGET_OBJECTS:kernel_objs> gfx3d $<TARGET_OBJECTS:gfx3d> ${KOS_ARCH_LDSCRIPT}
    VERBATIM
    COMMAND_EXPAND_LISTS
)

add_custom_target(kernel_bin ALL DEPENDS ${KERNEL_BIN})

# The kernel and a Ring 3 program are i386 ELF32 (#379; the x86_64 profile
# has its own check-arch for its ELF64 kernel)
add_custom_target(check-arch
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/check_elf_arch.py"
            --class ${KOS_ARCH_ELF_CLASS} --machine "${KOS_ARCH_ELF_MACHINE}" ${KERNEL_BIN} "${KOS_USER_HELLO_ELF}"
    DEPENDS kernel_bin "${KOS_USER_HELLO_ELF}" VERBATIM)

# Also drop a copy next to sources for convenience
add_custom_command(TARGET kernel_bin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy ${KERNEL_BIN} ${KOS_ROOT_DIR}/mykernel.bin
)

endif()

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

# Bundle separate freestanding ELF32 demos. They share source with the
# explicit legacy builds, but never link the legacy API table stubs.
set(KOS_GFX_DEMO_CFLAGS -m32 -march=i386 -O2 -ffreestanding -fno-builtin
    -fno-pie -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables)
add_library(gfx_demo_runtime OBJECT
    ${KOS_ROOT_DIR}/user/crt0.S
    ${KOS_ROOT_DIR}/user/gfx_demo_runtime.c
    ${KOS_SRC_DIR}/libc/stdio.c
    ${KOS_SRC_DIR}/lib/libc/string.c)
target_include_directories(gfx_demo_runtime PRIVATE ${KOS_INCLUDE_DIR})
target_compile_options(gfx_demo_runtime PRIVATE ${KOS_GFX_DEMO_CFLAGS})
foreach(demo IN ITEMS gfxtest gfxdemo cube3d)
    add_library(${demo}_isolated OBJECT ${KOS_ROOT_DIR}/application/${demo}.c)
    target_include_directories(${demo}_isolated PRIVATE ${KOS_INCLUDE_DIR})
    target_compile_options(${demo}_isolated PRIVATE ${KOS_GFX_DEMO_CFLAGS})
    target_compile_definitions(${demo}_isolated PRIVATE KOS_RING3_GRAPHICS_DEMO main=kos_demo_main)
    set(DEMO_EXTRA)
    set(DEMO_DEPS)
    if(demo STREQUAL "cube3d")
        # Same protected syscall adapter as gputri and gpuscene. Without
        # it backend.c's weak g3d_system_device() always returns NULL.
        target_sources(cube3d_isolated PRIVATE ${KOS_ROOT_DIR}/libgfx3d/user_device.c)
        target_compile_definitions(cube3d_isolated PRIVATE KOS_G3D_RING3_NATIVE)
        set(DEMO_EXTRA $<TARGET_OBJECTS:gfx3d>)
        set(DEMO_DEPS gfx3d ${DEMO_EXTRA})
    elseif(demo STREQUAL "gfxdemo")
        target_sources(gfxdemo_isolated PRIVATE ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp)
    endif()
    set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/${demo}-user.elf")
    set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/${demo}-user-embedded.S")
    add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
                -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
                $<TARGET_OBJECTS:${demo}_isolated> $<TARGET_OBJECTS:gfx_demo_runtime> ${DEMO_EXTRA}
        DEPENDS ${demo}_isolated gfx_demo_runtime ${DEMO_DEPS}
                $<TARGET_OBJECTS:${demo}_isolated> $<TARGET_OBJECTS:gfx_demo_runtime>
                "${KOS_ROOT_DIR}/user/user_i386.ld"
        COMMAND_EXPAND_LISTS VERBATIM)
    configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
    set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
    target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
endforeach()

# Dedicated protected system GPU programs; same isolated graphics runtime.
foreach(demo IN ITEMS gpuinfo gputri gpuscene gpucompute)
    add_library(${demo}_isolated OBJECT ${KOS_ROOT_DIR}/user/${demo}.c)
    target_include_directories(${demo}_isolated PRIVATE ${KOS_INCLUDE_DIR})
    target_compile_options(${demo}_isolated PRIVATE ${KOS_GFX_DEMO_CFLAGS} -Wall -Wextra -Werror)
    target_compile_definitions(${demo}_isolated PRIVATE main=kos_demo_main)
    set(DEMO_EXTRA)
    set(DEMO_DEPS)
    if(NOT demo STREQUAL "gpuinfo" AND NOT demo STREQUAL "gpucompute")
        target_sources(${demo}_isolated PRIVATE ${KOS_ROOT_DIR}/libgfx3d/user_device.c)
        target_compile_definitions(${demo}_isolated PRIVATE KOS_G3D_RING3_NATIVE)
        set(DEMO_EXTRA $<TARGET_OBJECTS:gfx3d>)
        set(DEMO_DEPS gfx3d ${DEMO_EXTRA})
    endif()
    set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/${demo}.uelf")
    set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/${demo}-user-embedded.S")
    add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
                -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
                $<TARGET_OBJECTS:${demo}_isolated> $<TARGET_OBJECTS:gfx_demo_runtime> ${DEMO_EXTRA}
        DEPENDS ${demo}_isolated gfx_demo_runtime ${DEMO_DEPS}
                $<TARGET_OBJECTS:${demo}_isolated> $<TARGET_OBJECTS:gfx_demo_runtime>
                "${KOS_ROOT_DIR}/user/user_i386.ld"
        COMMAND_EXPAND_LISTS VERBATIM)
    configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
    set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
    target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
    list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin ${demo} "${KOS_DEMO_ELF}")
    list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_DEMO_ELF}")
endforeach()

# KOs presentation programs: deterministic bounded raster derived from the
# existing logo asset; no kernel framebuffer address or global drawing API.
# Preserve all original pixels without embedding the 4-byte printable
# encoding in the kernel's scarce shared low-memory region.
set(KOS_KERNEL_LOGO "${CMAKE_CURRENT_BINARY_DIR}/kernel_logo_generated.h")
add_custom_command(OUTPUT "${KOS_KERNEL_LOGO}"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/presentation_logo.py"
        "${KOS_INCLUDE_DIR}/common/logo.h" "${KOS_KERNEL_LOGO}" --kernel
    DEPENDS "${KOS_INCLUDE_DIR}/common/logo.h" "${KOS_ROOT_DIR}/../tools/presentation_logo.py"
    VERBATIM)
add_custom_target(kernel-logo DEPENDS "${KOS_KERNEL_LOGO}")
add_dependencies(kernel_objs kernel-logo)
set_source_files_properties("${KOS_SRC_DIR}/console/logo.cpp" PROPERTIES
    OBJECT_DEPENDS "${KOS_KERNEL_LOGO}")
target_include_directories(kernel_objs PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

set(KOS_PRESENT_LOGO "${CMAKE_CURRENT_BINARY_DIR}/presentation_logo_generated.h")
add_custom_command(OUTPUT "${KOS_PRESENT_LOGO}"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/presentation_logo.py"
        "${KOS_INCLUDE_DIR}/common/logo.h" "${KOS_PRESENT_LOGO}"
    DEPENDS "${KOS_INCLUDE_DIR}/common/logo.h" "${KOS_ROOT_DIR}/../tools/presentation_logo.py"
    VERBATIM)
add_custom_target(presentation-logo DEPENDS "${KOS_PRESENT_LOGO}")
foreach(demo IN ITEMS gfxinfo logo logo32 gfxinit gfxclear cursor mousedbg mousespace pipes mkpipe rmpipe mqueues mkmq rmmq mqsend mqrecv whoami adduser passwd su logout ls logs)
    add_library(${demo}_isolated OBJECT ${KOS_ROOT_DIR}/user/${demo}.c)
    if(demo STREQUAL "logs")
        # The log viewer: entries and filters, its window/panel, the window's font
        target_sources(${demo}_isolated PRIVATE ${KOS_ROOT_DIR}/user/logs_view.c
            ${KOS_ROOT_DIR}/user/logs_screen.c ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp)
    endif()
    target_include_directories(${demo}_isolated PRIVATE ${KOS_INCLUDE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
    target_compile_options(${demo}_isolated PRIVATE ${KOS_GFX_DEMO_CFLAGS} -Wall -Wextra -Werror)
    target_compile_definitions(${demo}_isolated PRIVATE main=kos_demo_main)
    if(demo STREQUAL "logo" OR demo STREQUAL "logo32" OR demo STREQUAL "gfxinit")
        add_dependencies(${demo}_isolated presentation-logo)
    endif()
    set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/${demo}.uelf")
    set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/${demo}-user-embedded.S")
    add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
            $<TARGET_OBJECTS:${demo}_isolated> $<TARGET_OBJECTS:gfx_demo_runtime>
        DEPENDS ${demo}_isolated gfx_demo_runtime
            $<TARGET_OBJECTS:${demo}_isolated> $<TARGET_OBJECTS:gfx_demo_runtime>
            "${KOS_ROOT_DIR}/user/user_i386.ld"
        COMMAND_EXPAND_LISTS VERBATIM)
    configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
    set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
    target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
    list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin ${demo} "${KOS_DEMO_ELF}")
    list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_DEMO_ELF}")
endforeach()

if(KOS_USER_PORTCHECK)
    # webserver (#615): the TcpWebServer role's verified image, on the
    # engine's KOs socket adapter; only where the kernel has that listener
    # The engine (config, router, exchange, HTTP, static module) and its
    # KOs adapters: sockets (#615) and the read-only web root (#617)
    file(GLOB KOS_WEBSERVER_ENGINE_SOURCES CONFIGURE_DEPENDS "${KOS_ROOT_DIR}/user/webserver/*.c")
    add_library(webserver_isolated OBJECT ${KOS_ROOT_DIR}/user/webserver.c
        ${KOS_WEBSERVER_ENGINE_SOURCES}
        ${KOS_ROOT_DIR}/user/webserver/platform/ws_kos_net.c
        ${KOS_ROOT_DIR}/user/webserver/platform/ws_kos_fs.c)
    target_include_directories(webserver_isolated PRIVATE ${KOS_INCLUDE_DIR})
    target_compile_options(webserver_isolated PRIVATE ${KOS_GFX_DEMO_CFLAGS} -std=gnu11 -Wall -Wextra -Werror)
    target_compile_definitions(webserver_isolated PRIVATE main=kos_demo_main)
    # HTTPS (#619): the TLS adapter and KOs's entropy driver, compiled as
    # the server profile of Mbed TLS is, linked with that library
    set(KOS_WEBSERVER_TLS_OBJ_DIR "${CMAKE_CURRENT_BINARY_DIR}/webserver-tls-obj")
    set(KOS_WEBSERVER_TLS_SOURCES webserver/tls/ws_kos_tls.c web_tls_entropy.c web_tls_libc.c web_entropy.c
        tls_compiler_rt.c)
    set(KOS_WEBSERVER_TLS_OBJS)
    file(GLOB KOS_WEBSERVER_ENGINE_HEADERS CONFIGURE_DEPENDS "${KOS_ROOT_DIR}/user/webserver/*.h")
    foreach(src IN LISTS KOS_WEBSERVER_TLS_SOURCES)
        get_filename_component(stem "${src}" NAME_WE)
        set(obj "${KOS_WEBSERVER_TLS_OBJ_DIR}/${stem}.o")
        add_custom_command(OUTPUT "${obj}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${KOS_WEBSERVER_TLS_OBJ_DIR}"
            COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" ${KOS_TLS_SERVER_CFLAGS} -O2 -Wall -Wextra -Werror
                    -I "${KOS_INCLUDE_DIR}" -I "${KOS_ROOT_DIR}/user" -c "${KOS_ROOT_DIR}/user/${src}" -o "${obj}"
            DEPENDS "${KOS_ROOT_DIR}/user/${src}" "${KOS_TLS_SERVER_LIB}" ${KOS_WEBSERVER_ENGINE_HEADERS}
                    "${KOS_ROOT_DIR}/user/webserver/tls/ws_kos_tls.h" "${KOS_ROOT_DIR}/user/web_entropy.h"
                    "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
            VERBATIM)
        list(APPEND KOS_WEBSERVER_TLS_OBJS "${obj}")
    endforeach()
    set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/webserver.uelf")
    set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/webserver-user-embedded.S")
    set(demo webserver)
    add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 --gc-sections -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
            $<TARGET_OBJECTS:gfx_demo_runtime> $<TARGET_OBJECTS:webserver_isolated>
            ${KOS_WEBSERVER_TLS_OBJS} --start-group "${KOS_TLS_SERVER_LIB}" --end-group
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py" --check-elf "${KOS_DEMO_ELF}" "${KOS_TLS_SERVER_DIR}"
        DEPENDS webserver_isolated gfx_demo_runtime
            $<TARGET_OBJECTS:webserver_isolated> $<TARGET_OBJECTS:gfx_demo_runtime>
            ${KOS_WEBSERVER_TLS_OBJS} "${KOS_TLS_SERVER_LIB}"
            "${KOS_ROOT_DIR}/user/user_i386.ld"
        COMMAND_EXPAND_LISTS VERBATIM)
    configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
    set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
    target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
    list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin webserver "${KOS_DEMO_ELF}")
    list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_DEMO_ELF}")
endif()

# Protected offline browser; reuse the graphical syscall runtime, never the legacy table.
add_library(browser_image_decoder OBJECT ${KOS_ROOT_DIR}/user/web_image.c)
target_include_directories(browser_image_decoder PRIVATE
    ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/application/ogg/shim)
target_compile_options(browser_image_decoder PRIVATE ${KOS_GFX_DEMO_CFLAGS} -Wall -Wextra -Werror)
# The browser's chrome and network: it never parses HTML or CSS (#171)
add_library(browser_isolated OBJECT
    ${KOS_ROOT_DIR}/user/browser_offline.c ${KOS_ROOT_DIR}/user/web_url.c
    ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp)
target_include_directories(browser_isolated PRIVATE ${KOS_INCLUDE_DIR})
target_compile_options(browser_isolated PRIVATE ${KOS_GFX_DEMO_CFLAGS} -Wall -Wextra -Werror)
# The bundled QuickJS for the renderer's scripts (#162, kernel/docs/browser-js.md):
# built freestanding from the pinned archive in kernel/vendor/quickjs, checked
# against its SHA-256 here, with KOs's own libc and libm; nothing is downloaded.
set(KOS_JS_DIR "${CMAKE_CURRENT_BINARY_DIR}/kosjs")
set(KOS_JS_ARCHIVE "${KOS_ROOT_DIR}/vendor/quickjs/quickjs-2026-06-04.tar.xz")
set(KOS_JS_LIB "${KOS_JS_DIR}/libkosjs.a")
file(GLOB KOS_JS_LIBC_HEADERS "${KOS_ROOT_DIR}/user/js_libc/*.h" "${KOS_ROOT_DIR}/user/js_libc/sys/*.h")
add_custom_command(OUTPUT "${KOS_JS_LIB}"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_js_lib.py" "${KOS_JS_ARCHIVE}" "${KOS_JS_DIR}"
            --cc "${CMAKE_C_COMPILER}"
    DEPENDS "${KOS_JS_ARCHIVE}" "${KOS_ROOT_DIR}/../tools/kos_js_lib.py" ${KOS_JS_LIBC_HEADERS}
            "${KOS_ROOT_DIR}/user/js_runtime.c" "${KOS_ROOT_DIR}/user/js_runtime.h"
            "${KOS_ROOT_DIR}/user/js_math.c" "${KOS_ROOT_DIR}/user/js_page.c" "${KOS_ROOT_DIR}/user/js_page.h"
            "${KOS_ROOT_DIR}/user/js_dom.c" "${KOS_ROOT_DIR}/user/js_dom.h" "${KOS_ROOT_DIR}/user/js_dom.js"
    COMMENT "Building the bundled QuickJS (freestanding i386)"
    VERBATIM)
add_custom_target(kos_js_lib DEPENDS "${KOS_JS_LIB}")
# Its renderer (#171, phase 2): one isolated process per document, started by
# the kernel from this embedded image (process/web_render_channel.cpp), with
# no files, network, window or console. It runs the page's scripts (#162).
add_library(webrender_isolated OBJECT
    ${KOS_ROOT_DIR}/user/webrender.c ${KOS_ROOT_DIR}/user/webrender_js.c ${KOS_ROOT_DIR}/user/webrender_dom.c
    ${KOS_ROOT_DIR}/user/tls_compiler_rt.c ${KOS_ROOT_DIR}/user/web_url.c
    ${KOS_ROOT_DIR}/user/web_dom.c ${KOS_ROOT_DIR}/user/web_utf8.c
    ${KOS_ROOT_DIR}/user/web_css.c ${KOS_ROOT_DIR}/user/web_page_css.c ${KOS_ROOT_DIR}/user/web_layout.c
    ${KOS_ROOT_DIR}/user/web_font.c ${KOS_ROOT_DIR}/user/web_assets.c
    ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp)
target_include_directories(webrender_isolated PRIVATE ${KOS_INCLUDE_DIR})
# Web pages (#171) are larger than the built-in ones: these budgets apply to
# every object of the renderer (web_dom.h, web_layout.h)
target_compile_definitions(webrender_isolated PRIVATE WEB_DOM_INPUT_MAX=262144u WEB_DOM_NODE_MAX=4096u
    WEB_DOM_TEXT_MAX=65000u WEB_PAINT_LIMIT=24576u)
target_compile_options(webrender_isolated PRIVATE ${KOS_GFX_DEMO_CFLAGS} -Wall -Wextra -Werror)
set(demo webrender)
set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/webrender-user.elf")
set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/webrender-user-embedded.S")
add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 --gc-sections -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
            $<TARGET_OBJECTS:gfx_demo_runtime> $<TARGET_OBJECTS:webrender_isolated>
            $<TARGET_OBJECTS:browser_image_decoder> "${KOS_JS_LIB}"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py" --check-elf "${KOS_DEMO_ELF}" "${KOS_JS_DIR}"
    DEPENDS webrender_isolated gfx_demo_runtime browser_image_decoder kos_js_lib "${KOS_JS_LIB}"
            $<TARGET_OBJECTS:webrender_isolated> $<TARGET_OBJECTS:gfx_demo_runtime>
            $<TARGET_OBJECTS:browser_image_decoder> "${KOS_ROOT_DIR}/user/user_i386.ld"
    COMMAND_EXPAND_LISTS VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
# The browser's network (#171): HTTP and TLS 1.3 over the bundled Mbed TLS,
# compiled as ipinfo's TLS client is, with the same pinned Mozilla roots
set(KOS_BROWSER_NET_OBJ_DIR "${CMAKE_CURRENT_BINARY_DIR}/browser-net-obj")
set(KOS_BROWSER_ROOTS_S "${CMAKE_CURRENT_BINARY_DIR}/browser-roots.S")
file(WRITE "${KOS_BROWSER_ROOTS_S}"
    ".section .rodata\n.balign 4\n.global kos_browser_roots, kos_browser_roots_end\n"
    "kos_browser_roots:\n    .incbin \"${KOS_USER_CA_KCA}\"\nkos_browser_roots_end:\n"
    ".section .note.GNU-stack,\"\",@progbits\n")
set(KOS_BROWSER_NET_SOURCES browser_net.c web_http.c web_tls.c web_tls_entropy.c web_tls_libc.c
    web_entropy.c web_utc.c tls_compiler_rt.c)
set(KOS_BROWSER_NET_OBJS)
foreach(src IN LISTS KOS_BROWSER_NET_SOURCES)
    get_filename_component(stem "${src}" NAME_WE)
    set(obj "${KOS_BROWSER_NET_OBJ_DIR}/${stem}.o")
    add_custom_command(OUTPUT "${obj}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${KOS_BROWSER_NET_OBJ_DIR}"
        COMMAND ${CMAKE_C_COMPILER_LAUNCHER} "${CMAKE_C_COMPILER}" ${KOS_TLS_CFLAGS} -O2 -Wall -Wextra -Werror
                -I "${KOS_INCLUDE_DIR}" -I "${KOS_ROOT_DIR}/user" -c "${KOS_ROOT_DIR}/user/${src}" -o "${obj}"
        DEPENDS "${KOS_ROOT_DIR}/user/${src}" ${KOS_USER_IPINFO_HEADERS} "${KOS_TLS_LIB}"
                "${KOS_ROOT_DIR}/user/browser_net.h" "${KOS_ROOT_DIR}/user/web_http.h"
                "${KOS_ROOT_DIR}/user/web_url.h" "${KOS_ROOT_DIR}/user/web_roots.h"
                "${KOS_INCLUDE_DIR}/kos/user_tcp.h" "${KOS_INCLUDE_DIR}/kos/user_dns.h"
                "${KOS_INCLUDE_DIR}/kos/user_syscall.h"
        VERBATIM)
    list(APPEND KOS_BROWSER_NET_OBJS "${obj}")
endforeach()
set(demo browser)
set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/browser-user.elf")
set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/browser-user-embedded.S")
add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
    COMMAND "${CMAKE_C_COMPILER}" -m32 -c "${KOS_BROWSER_ROOTS_S}" -o "${KOS_BROWSER_NET_OBJ_DIR}/roots.o"
    COMMAND "${CMAKE_LINKER}" -m elf_i386 --gc-sections -z max-page-size=0x1000 --build-id=none
            -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
            $<TARGET_OBJECTS:gfx_demo_runtime> $<TARGET_OBJECTS:browser_isolated>
            ${KOS_BROWSER_NET_OBJS} "${KOS_BROWSER_NET_OBJ_DIR}/roots.o" --start-group "${KOS_TLS_LIB}" --end-group
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/kos_tls_lib.py" --check-elf "${KOS_DEMO_ELF}" "${KOS_TLS_DIR}"
    DEPENDS browser_isolated gfx_demo_runtime
            $<TARGET_OBJECTS:browser_isolated>
            $<TARGET_OBJECTS:gfx_demo_runtime> "${KOS_ROOT_DIR}/user/user_i386.ld"
            ${KOS_BROWSER_NET_OBJS} "${KOS_TLS_LIB}" "${KOS_USER_CA_KCA}" "${KOS_BROWSER_ROOTS_S}"
    COMMAND_EXPAND_LISTS VERBATIM)
configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
# The existing standalone Ring 3 browser is now installed in the seed.
# Its embedded bytes are only the launcher's immutable integrity reference.
list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin browser "${KOS_DEMO_ELF}")
list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_DEMO_ELF}")

# Opt-in isolated document worker; the normal browser remains offline.
option(KOS_WEB_FETCH_LAB "Let KOs Browser reach the two QEMU fixture origins of tools/browser_fetch_test.py (CI only)" OFF)
if(KOS_WEB_FETCH_LAB)
    target_compile_definitions(kernel_objs PRIVATE KOS_WEB_FETCH_LAB)
endif()
option(KOS_WEB_RENDERER_LAB "Enable the isolated web renderer fixture broker" OFF)
if(KOS_WEB_RENDERER_LAB)
    target_compile_definitions(kernel_objs PRIVATE KOS_WEB_RENDERER_LAB)
    add_library(web_renderer_lab OBJECT
        ${KOS_ROOT_DIR}/user/web_renderer_lab.c ${KOS_ROOT_DIR}/user/web_dom.c
        ${KOS_ROOT_DIR}/user/web_utf8.c ${KOS_ROOT_DIR}/user/web_css.c
        ${KOS_ROOT_DIR}/user/crt0.S ${KOS_SRC_DIR}/lib/libc/string.c)
    target_include_directories(web_renderer_lab PRIVATE ${KOS_INCLUDE_DIR})
    target_compile_options(web_renderer_lab PRIVATE ${KOS_GFX_DEMO_CFLAGS} -Wall -Wextra -Werror)
    set(demo web_renderer_lab)
    set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/web-renderer-lab-user.elf")
    set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/web-renderer-lab-user-embedded.S")
    add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
                -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
                $<TARGET_OBJECTS:web_renderer_lab>
        DEPENDS web_renderer_lab $<TARGET_OBJECTS:web_renderer_lab> "${KOS_ROOT_DIR}/user/user_i386.ld"
        COMMAND_EXPAND_LISTS VERBATIM)
    configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
    set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
    target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
endif()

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

# Ring 3 terminal audio: decoders and the PCM writer live in separate ELF32s.
add_library(audio_app_runtime OBJECT
    ${KOS_ROOT_DIR}/user/crt0.S
    ${KOS_ROOT_DIR}/user/audio_app_runtime.c
    ${KOS_SRC_DIR}/libc/stdio.c
    ${KOS_SRC_DIR}/lib/libc/string.c)
target_include_directories(audio_app_runtime PRIVATE ${KOS_INCLUDE_DIR})
target_compile_options(audio_app_runtime PRIVATE ${KOS_GFX_DEMO_CFLAGS})
add_library(player_gfx_runtime OBJECT ${KOS_ROOT_DIR}/user/gfx_demo_runtime.c)
target_include_directories(player_gfx_runtime PRIVATE ${KOS_INCLUDE_DIR})
target_compile_options(player_gfx_runtime PRIVATE ${KOS_GFX_DEMO_CFLAGS})
target_compile_definitions(player_gfx_runtime PRIVATE KOS_GFX_ONLY)
foreach(demo IN ITEMS audiodemo playwav playogg player hdainfo hdatone)
    set(AUDIO_SOURCE "${KOS_ROOT_DIR}/application/${demo}.c")
    set(AUDIO_EXTRA)
    set(AUDIO_DEPS)
    if(demo STREQUAL "audiodemo" OR demo STREQUAL "hdainfo" OR demo STREQUAL "hdatone")
        set(AUDIO_SOURCE "${KOS_ROOT_DIR}/user/${demo}.c")
    elseif(demo STREQUAL "playogg" OR demo STREQUAL "player")
        set(AUDIO_EXTRA $<TARGET_OBJECTS:vorbis_dec>)
        set(AUDIO_DEPS vorbis_dec ${AUDIO_EXTRA})
    endif()
    add_library(${demo}_isolated OBJECT "${AUDIO_SOURCE}")
    target_include_directories(${demo}_isolated PRIVATE ${KOS_INCLUDE_DIR})
    target_compile_options(${demo}_isolated PRIVATE ${KOS_GFX_DEMO_CFLAGS})
    target_compile_definitions(${demo}_isolated PRIVATE KOS_RING3_AUDIO_APP main=kos_audio_app_main)
    if(demo STREQUAL "player")
        target_sources(${demo}_isolated PRIVATE ${KOS_SRC_DIR}/graphics/font8x8_basic.cpp)
        list(APPEND AUDIO_EXTRA $<TARGET_OBJECTS:player_gfx_runtime>)
        list(APPEND AUDIO_DEPS player_gfx_runtime $<TARGET_OBJECTS:player_gfx_runtime>)
    endif()
    set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/${demo}-user.elf")
    if(demo STREQUAL "hdainfo" OR demo STREQUAL "hdatone")
        set(KOS_DEMO_ELF "${CMAKE_CURRENT_BINARY_DIR}/${demo}.uelf")
        list(APPEND KOS_DISK_SYSTEM_BIN_ARGS --system-bin ${demo} "${KOS_DEMO_ELF}")
        list(APPEND KOS_DISK_SYSTEM_BIN_DEPS "${KOS_DEMO_ELF}")
    endif()
    set(KOS_DEMO_EMBED "${CMAKE_CURRENT_BINARY_DIR}/${demo}-user-embedded.S")
    add_custom_command(OUTPUT "${KOS_DEMO_ELF}"
        COMMAND "${CMAKE_LINKER}" -m elf_i386 -z max-page-size=0x1000 --build-id=none
                -T "${KOS_ROOT_DIR}/user/user_i386.ld" -o "${KOS_DEMO_ELF}"
                $<TARGET_OBJECTS:${demo}_isolated> $<TARGET_OBJECTS:audio_app_runtime> ${AUDIO_EXTRA}
        DEPENDS ${demo}_isolated audio_app_runtime ${AUDIO_DEPS}
                $<TARGET_OBJECTS:${demo}_isolated> $<TARGET_OBJECTS:audio_app_runtime>
                "${KOS_ROOT_DIR}/user/user_i386.ld"
        COMMAND_EXPAND_LISTS VERBATIM)
    configure_file("${KOS_ROOT_DIR}/user/gfx_demo_embedded.S.in" "${KOS_DEMO_EMBED}" @ONLY)
    set_source_files_properties("${KOS_DEMO_EMBED}" PROPERTIES OBJECT_DEPENDS "${KOS_DEMO_ELF}")
    target_sources(kernel_objs PRIVATE "${KOS_DEMO_EMBED}")
endforeach()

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
# Host tests of the CPU telemetry's samples (#80: windows, percentiles, wrap)
# of the CPU model against the Python reference (#79) and of its files of
# variable size (#274) and the models of several sizes (#279), and of the background
# quota's rules and budget (#78), and of the adaptive service's decisions (#82)
add_custom_target(telemetry_tests
    COMMAND ${KOS_HOST_COMPILE} c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -DKOS_TELEMETRY_HOST -I${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/tests/telemetry/test_cpu_telemetry.cpp
            ${KOS_SRC_DIR}/process/cpu_telemetry_stats.cpp ${KOS_SRC_DIR}/process/cpu_model.cpp
            ${KOS_SRC_DIR}/process/cpu_model_check.cpp ${KOS_SRC_DIR}/process/cpu_quota_policy.cpp
            ${KOS_SRC_DIR}/process/cpu_model_file.cpp ${KOS_SRC_DIR}/process/cpu_model_file_check.cpp
            -o ${CMAKE_BINARY_DIR}/telemetry_test
    COMMAND ${KOS_HOST_COMPILE} c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -DKOS_TELEMETRY_HOST -I${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/tests/telemetry/test_cpu_adaptive.cpp
            ${KOS_SRC_DIR}/process/cpu_adaptive.cpp ${KOS_SRC_DIR}/process/cpu_adaptive_pilot.cpp
            ${KOS_SRC_DIR}/process/cpu_model.cpp ${KOS_SRC_DIR}/process/cpu_quota_policy.cpp
            ${KOS_SRC_DIR}/process/cpu_model_place.cpp
            -o ${CMAKE_BINARY_DIR}/adaptive_test
    COMMAND c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -DKOS_TELEMETRY_HOST -I${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/tests/telemetry/test_cpu_experience.cpp
            ${KOS_SRC_DIR}/process/cpu_experience.cpp ${KOS_SRC_DIR}/process/cpu_model.cpp
            ${KOS_SRC_DIR}/process/cpu_model_check.cpp ${KOS_SRC_DIR}/process/cpu_model_file.cpp
            ${KOS_SRC_DIR}/process/cpu_model_file_check.cpp
            -o ${CMAKE_BINARY_DIR}/experience_test
    COMMAND c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -DKOS_TELEMETRY_HOST -I${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/tests/telemetry/test_cpu_learn.cpp
            ${KOS_SRC_DIR}/process/cpu_learn.cpp ${KOS_SRC_DIR}/process/cpu_experience.cpp
            ${KOS_SRC_DIR}/process/cpu_model.cpp ${KOS_SRC_DIR}/process/cpu_model_check.cpp
            ${KOS_SRC_DIR}/process/cpu_model_file.cpp ${KOS_SRC_DIR}/process/cpu_model_file_check.cpp
            -o ${CMAKE_BINARY_DIR}/learn_test
    COMMAND c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -DKOS_TELEMETRY_HOST -I${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/tests/telemetry/test_cpu_weights.cpp
            ${KOS_SRC_DIR}/process/cpu_weights.cpp ${KOS_SRC_DIR}/process/cpu_experience.cpp
            ${KOS_SRC_DIR}/process/cpu_model.cpp ${KOS_SRC_DIR}/process/cpu_model_check.cpp
            ${KOS_SRC_DIR}/process/cpu_model_file.cpp ${KOS_SRC_DIR}/process/cpu_model_file_check.cpp
            -o ${CMAKE_BINARY_DIR}/weights_test
    COMMAND c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -DKOS_TELEMETRY_HOST -I${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/tests/telemetry/test_cpu_shadow.cpp
            ${KOS_SRC_DIR}/process/cpu_shadow.cpp ${KOS_SRC_DIR}/process/cpu_learn.cpp
            ${KOS_SRC_DIR}/process/cpu_experience.cpp ${KOS_SRC_DIR}/process/cpu_model.cpp
            ${KOS_SRC_DIR}/process/cpu_model_check.cpp ${KOS_SRC_DIR}/process/cpu_model_file.cpp
            ${KOS_SRC_DIR}/process/cpu_model_file_check.cpp
            -o ${CMAKE_BINARY_DIR}/shadow_test
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/cpu_model_ref.py --check
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/cpu_model_file.py selftest
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/cpu_model_sizes.py selftest
    COMMAND ${CMAKE_BINARY_DIR}/telemetry_test
    COMMAND ${CMAKE_BINARY_DIR}/adaptive_test
    COMMAND ${CMAKE_BINARY_DIR}/experience_test
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/cpu_experience.py selftest
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/cpu_learning_signal.py --selftest
    COMMAND ${CMAKE_BINARY_DIR}/learn_test
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/cpu_learn.py selftest
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/cpu_learn.py compare ${CMAKE_BINARY_DIR}/learn_test
    COMMAND ${CMAKE_BINARY_DIR}/weights_test
    COMMAND ${CMAKE_BINARY_DIR}/shadow_test
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/cpu_weights.py check ${CMAKE_BINARY_DIR}/weights_test
    COMMENT "Building and running the CPU telemetry host tests"
    VERBATIM)
add_custom_target(audio_tests
    COMMAND ${KOS_HOST_COMPILE} c++ ${AUDIO_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/audio/test_audio_service.cpp
            ${KOS_ROOT_DIR}/src/audio/audio_service.cpp -o ${CMAKE_BINARY_DIR}/audio_test_service
    COMMAND ${CMAKE_BINARY_DIR}/audio_test_service
    COMMENT "Building and running the audio service host tests"
    VERBATIM)
# The WAV parser of playwav (#37): files built in memory, truncated and damaged
# The game ceniza (kernel/docs/ceniza.md), an example program built with kcc
# in KOs (disk/home/examples/ceniza): level, rules, renderer (drawn with
# libgfx3d on the CPU) and mixer, on the build machine with the sanitizers
set(CENIZA_DIR ${KOS_ROOT_DIR}/../disk/home/examples/ceniza)
# Everything but app/, which needs KOs
file(GLOB CENIZA_MODULES CONFIGURE_DEPENDS
    ${CENIZA_DIR}/game/*.c ${CENIZA_DIR}/gfx/*.c ${CENIZA_DIR}/audio/*.c)
add_custom_target(ceniza_tests
    COMMAND ${KOS_HOST_COMPILE} cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -I${KOS_ROOT_DIR}/tests/gfx3d/host -I${KOS_INCLUDE_DIR} -I${KOS_ROOT_DIR}/libgfx3d
            -I${CENIZA_DIR}
            ${KOS_ROOT_DIR}/tests/ceniza/test_ceniza.c
            ${CENIZA_MODULES} ${GFX3D_SOURCES}
            -lm -o ${CMAKE_BINARY_DIR}/ceniza_test
    COMMAND ${CMAKE_BINARY_DIR}/ceniza_test
    COMMAND ${KOS_HOST_COMPILE} cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -I${KOS_ROOT_DIR}/tests/gfx3d/host -I${KOS_INCLUDE_DIR} -I${KOS_ROOT_DIR}/libgfx3d
            -I${CENIZA_DIR}
            ${KOS_ROOT_DIR}/tests/ceniza/test_screen.c
            ${CENIZA_DIR}/app/options.c ${CENIZA_DIR}/app/screen.c ${CENIZA_DIR}/gfx/atlas.c
            ${GFX3D_SOURCES}
            -lm -o ${CMAKE_BINARY_DIR}/ceniza_screen_test
    COMMAND ${CMAKE_BINARY_DIR}/ceniza_screen_test
    COMMENT "Building and running the ceniza host tests"
    VERBATIM)
# Actual KCC compile and gameplay; optional VirGL profiles are invoked with
# tools/ring3_ceniza_gpu_test.py ISO SEED virgl scanout on a suitable GL host.
add_custom_target(ring3-ceniza-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_ceniza_gpu_test.py" "${ISO_OUT}" "${KOS_SEED}" cpu
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
# Time zones of the desktop's clocks (kernel/docs/date_time.md)
# Host tests of the PCI inventory of GPU, network and audio devices (#331).
add_custom_target(pci_inventory_tests
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_pci_inventory.cpp
            -o ${CMAKE_BINARY_DIR}/pci_inventory_test
    COMMAND ${CMAKE_BINARY_DIR}/pci_inventory_test
    COMMENT "Building and running the PCI inventory host tests"
    VERBATIM)
add_custom_target(time_tests
    COMMAND ${KOS_HOST_COMPILE} c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -I${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/tests/time/test_time_zone.cpp ${KOS_SRC_DIR}/kernel/time_zone.cpp
            -o ${CMAKE_BINARY_DIR}/time_zone_test
    COMMAND ${CMAKE_BINARY_DIR}/time_zone_test
    COMMENT "Building and running the time zone host tests"
    VERBATIM)
# Host tests of SMBIOS discovery (#328), decoding (#329), firmware (#330), disks (#332)
# the Ring 3 view with its redaction (#333), System Info's Hardware tab with the clipboard (#334)
# and lshw's text and JSON (#335); the coherence matrix of all of them (#336).
add_custom_target(hwinfo_tests
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_smbios.cpp
            -o ${CMAKE_BINARY_DIR}/smbios_test
    COMMAND ${CMAKE_BINARY_DIR}/smbios_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_smbios_decode.cpp
            -o ${CMAKE_BINARY_DIR}/smbios_decode_test
    COMMAND ${CMAKE_BINARY_DIR}/smbios_decode_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_smbios_firmware.cpp
            -o ${CMAKE_BINARY_DIR}/smbios_firmware_test
    COMMAND ${CMAKE_BINARY_DIR}/smbios_firmware_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_disk_inventory.cpp
            -o ${CMAKE_BINARY_DIR}/disk_inventory_test
    COMMAND ${CMAKE_BINARY_DIR}/disk_inventory_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_inventory_view.cpp
            -o ${CMAKE_BINARY_DIR}/inventory_view_test
    COMMAND ${CMAKE_BINARY_DIR}/inventory_view_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_hardware_tab.cpp
            -o ${CMAKE_BINARY_DIR}/hardware_tab_test
    COMMAND ${CMAKE_BINARY_DIR}/hardware_tab_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_lshw_report.cpp
            -o ${CMAKE_BINARY_DIR}/lshw_report_test
    COMMAND ${CMAKE_BINARY_DIR}/lshw_report_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hwinfo/test_inventory_matrix.cpp
            -o ${CMAKE_BINARY_DIR}/inventory_matrix_test
    COMMAND ${CMAKE_BINARY_DIR}/inventory_matrix_test
    COMMENT "Building and running the hardware inventory host tests"
    VERBATIM)
# The boot information contract (#381): Multiboot1/2, incomplete, overlapping
# and >4 GiB maps, overflow, malformed blocks, the early frame allocator
add_custom_target(boot_info_tests
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/boot/test_boot_info.cpp
            -o ${CMAKE_BINARY_DIR}/boot_info_test
    COMMAND ${CMAKE_BINARY_DIR}/boot_info_test
    COMMENT "Building and running the boot information host tests"
    VERBATIM)
add_custom_target(net_tests
    COMMAND ${KOS_HOST_COMPILE} c++ -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -I${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/tests/net/test_dns_message.cpp ${KOS_SRC_DIR}/net/dns_message.cpp
            ${KOS_SRC_DIR}/net/ipinfo.cpp ${KOS_SRC_DIR}/net/whois.cpp ${KOS_SRC_DIR}/net/rdap.cpp
            -o ${CMAKE_BINARY_DIR}/dns_message_test
    COMMAND ${CMAKE_BINARY_DIR}/dns_message_test
    COMMAND ${KOS_HOST_COMPILE} cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            -I${KOS_ROOT_DIR}/user ${KOS_ROOT_DIR}/tests/net/test_rdap_json.c ${KOS_ROOT_DIR}/user/rdap_json.c
            -o ${CMAKE_BINARY_DIR}/rdap_json_test
    COMMAND ${CMAKE_BINARY_DIR}/rdap_json_test
    COMMAND python3 -B ${KOS_ROOT_DIR}/../tools/rdap_bootstrap.py ${KOS_ROOT_DIR}/vendor/iana-rdap
            --check ${KOS_SRC_DIR}/net/rdap_bootstrap.inc
    COMMENT "Building and running the DNS message, ipinfo and RDAP host tests"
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
    # The kernel's certificate store (#620): replacement, rollback, crash recovery
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_compile.py" c++ -std=c++17 -O1 -g -Wall -Wextra -Werror
            -fsanitize=address,undefined -fno-sanitize-recover=all -I${KOS_ROOT_DIR}/tests/gfx3d/host -I${KOS_INCLUDE_DIR}
            ${KOS_ROOT_DIR}/tests/webserver/test_cert_store.cpp ${KOS_ROOT_DIR}/src/lib/cert_store_core.cpp
            -o ${CMAKE_BINARY_DIR}/webserver_cert_store_test
    COMMAND ${CMAKE_BINARY_DIR}/webserver_cert_store_test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/webserver_build_check.py"
    COMMENT "Building and running the web server engine host tests and build check"
    VERBATIM)
add_custom_target(wav_tests
    COMMAND ${KOS_HOST_COMPILE} cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all
            ${KOS_ROOT_DIR}/tests/wav/test_wav_parse.c -o ${CMAKE_BINARY_DIR}/wav_test_parse
    COMMAND ${CMAKE_BINARY_DIR}/wav_test_parse
    COMMENT "Building and running the WAV parser host tests"
    VERBATIM)
# The Ogg Vorbis decoder of playogg (#38): the test tune decoded page by page
# against stb_vorbis on the whole file, cut and damaged files, x87 math
add_custom_target(ogg_tests
    COMMAND ${KOS_HOST_COMPILE} cc -std=c11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -w
            ${KOS_ROOT_DIR}/tests/ogg/test_vorbis_dec.c -lm -o ${CMAKE_BINARY_DIR}/ogg_test_decoder
    COMMAND ${CMAKE_BINARY_DIR}/ogg_test_decoder ${KOS_ROOT_DIR}/../disk/usr/share/sounds/faro.ogg 1152000
            ${KOS_ROOT_DIR}/tests/ogg/short.ogg 96000
    COMMENT "Building and running the Ogg Vorbis decoder host tests"
    VERBATIM)
# The VirtIO PCI transport and split virtqueues (#45), the VirGL probe (#46),
# VirGL resources, transfers and fences (#47), drawing (#48, #49), depth and textures
# (#50, against libgfx3d), and libgfx3d drawing with them (#51): simulated devices
add_custom_target(virtio_tests
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virtio_pci.cpp
            ${KOS_ROOT_DIR}/src/drivers/virtio/virtio_pci.cpp -o ${CMAKE_BINARY_DIR}/virtio_test_pci
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_pci
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_probe.cpp -o ${CMAKE_BINARY_DIR}/virtio_test_virgl
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl_resources.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_resources
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_resources
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl_draw.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_draw.cpp
            -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_draw
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_draw
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl_compute.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_draw.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_compute.cpp -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_compute
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_compute
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} -DKOS_TELEMETRY_HOST ${KOS_ROOT_DIR}/tests/virtio/test_virgl_model.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_draw.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_compute.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_model.cpp
            ${KOS_SRC_DIR}/process/cpu_model.cpp ${KOS_SRC_DIR}/process/cpu_model_file.cpp
            -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_model
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_model
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl_memory.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_memory.cpp
            -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_memory
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_memory
    COMMAND ${KOS_HOST_COMPILE} cc ${GFX3D_TEST_FLAGS} -r -nostdlib ${GFX3D_SOURCES} -o ${CMAKE_BINARY_DIR}/virtio_test_gfx3d.o
    COMMAND ${KOS_HOST_COMPILE} c++ -I${KOS_ROOT_DIR}/tests/gfx3d/host ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_virgl_scene.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_draw.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_scene.cpp ${CMAKE_BINARY_DIR}/virtio_test_gfx3d.o
            -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_scene
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_scene
    COMMAND ${KOS_HOST_COMPILE} c++ -I${KOS_ROOT_DIR}/tests/gfx3d/host ${HDA_TEST_FLAGS} -I${KOS_ROOT_DIR}/libgfx3d
            ${KOS_ROOT_DIR}/tests/virtio/test_virgl_gfx3d.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_draw.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_scene.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_gfx3d.cpp
            ${CMAKE_BINARY_DIR}/virtio_test_gfx3d.o -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_gfx3d
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_gfx3d
    COMMAND ${KOS_HOST_COMPILE} c++ -I${KOS_ROOT_DIR}/tests/gfx3d/host ${HDA_TEST_FLAGS} -I${KOS_ROOT_DIR}/libgfx3d
            ${KOS_ROOT_DIR}/tests/virtio/test_virgl_present.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_resources.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_draw.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_scene.cpp ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_gfx3d.cpp
            ${KOS_ROOT_DIR}/src/drivers/gpu/virgl_present.cpp
            ${CMAKE_BINARY_DIR}/virtio_test_gfx3d.o -o ${CMAKE_BINARY_DIR}/virtio_test_virgl_present
    COMMAND ${CMAKE_BINARY_DIR}/virtio_test_virgl_present
    COMMENT "Building and running the VirtIO transport and VirGL host tests"
    VERBATIM)
add_custom_target(hda_tests
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hda/test_hda_reset.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_controller.cpp -o ${CMAKE_BINARY_DIR}/hda_test_reset
    COMMAND ${CMAKE_BINARY_DIR}/hda_test_reset
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hda/test_hda_codec.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_controller.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_command.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_codec.cpp -o ${CMAKE_BINARY_DIR}/hda_test_codec
    COMMAND ${CMAKE_BINARY_DIR}/hda_test_codec
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hda/test_hda_path.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_controller.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_command.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_codec.cpp
            ${KOS_ROOT_DIR}/src/drivers/audio/hda/hda_path.cpp -o ${CMAKE_BINARY_DIR}/hda_test_path
    COMMAND ${CMAKE_BINARY_DIR}/hda_test_path
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/hda/test_hda_stream.cpp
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
    COMMAND ${KOS_HOST_COMPILE} cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_raster.c ${GFX3D_SOURCES}
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_raster
    COMMAND ${KOS_HOST_COMPILE} cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_pipeline.c ${GFX3D_SOURCES} -lm
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_pipeline
    COMMAND ${KOS_HOST_COMPILE} cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_depth.c ${GFX3D_SOURCES} -lm
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_depth
    COMMAND ${KOS_HOST_COMPILE} cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_texture.c ${GFX3D_SOURCES} -lm
            -o ${CMAKE_BINARY_DIR}/gfx3d_test_texture
    COMMAND ${KOS_HOST_COMPILE} cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/test_backend.c ${GFX3D_SOURCES} -lm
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
    # add_app(NAME VORBIS) the Ogg Vorbis decoder, add_app(NAME O2) builds
    # it optimized (the others are built without -O).
    set(EXTRA_OBJS "")
    set(EXTRA_TARGETS "")
    if("GFX3D" IN_LIST ARGN)
        list(APPEND EXTRA_OBJS $<TARGET_OBJECTS:gfx3d>)
        list(APPEND EXTRA_TARGETS gfx3d)
    endif()
    if("VORBIS" IN_LIST ARGN)
        list(APPEND EXTRA_OBJS $<TARGET_OBJECTS:vorbis_dec>)
        list(APPEND EXTRA_TARGETS vorbis_dec)
    endif()
    add_library(${NAME}_obj OBJECT ${KOS_ROOT_DIR}/application/${NAME}.c)
    target_include_directories(${NAME}_obj PRIVATE ${KOS_INCLUDE_DIR} ${KOS_ROOT_DIR}/application)
    target_compile_options(${NAME}_obj PRIVATE -m32 -march=i386 -mno-sse -mno-mmx -mno-sse2 -ffreestanding -fno-builtin -fno-stack-protector)
    if("O2" IN_LIST ARGN)
        target_compile_options(${NAME}_obj PRIVATE -O2 -Wall -Wextra -Werror -Wno-misleading-indentation)
    endif()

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

add_app(echo)
add_app(mkdir)
add_app(memtest)
add_app(pwd)
add_app(cd)
add_app(free)
add_app(lshw)
add_app(init)
add_app(cat)
add_app(top)
add_app(ping)
add_app(mac)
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
add_app_cpp(ifconfig)

# Convenience aggregate
add_app(ss)

# Convenience aggregate
set(KOS_APPS
    echo mkdir memtest pwd cd free lshw init cat top ping
    mac reboot date shutdown mv tree process_monitor_app hardware_info_app lscpu ifconfig ss
    smpbench rm kcc ide gfxtest gfxdemo cube3d audiodemo playwav fputest playogg player)
set(KOS_APP_TARGETS)
set(KOS_APP_FILES)
foreach(name IN LISTS KOS_APPS)
    list(APPEND KOS_APP_TARGETS ${name}.elf)
    list(APPEND KOS_APP_FILES ${KOS_ROOT_DIR}/../disk/bin/${name}.elf)
endforeach()
add_custom_target(apps DEPENDS ${KOS_APP_TARGETS})

# Ensure apps are built before kernel
if(NOT KOS_CI_PREBUILT_PROFILE)
    add_dependencies(kernel_bin apps)
endif()

# -----------------------
# ISO generation
# -----------------------
set(ISO_DIR ${CMAKE_BINARY_DIR}/iso)
set(ISO_BOOT_DIR ${ISO_DIR}/boot)
set(ISO_GRUB_DIR ${ISO_BOOT_DIR}/grub)
set(ISO_OUT ${CMAKE_BINARY_DIR}/mykernel.iso)
option(KOS_TRUSTED_VM_ENTROPY "Trust RDSEED in an operator-controlled VM image" OFF)
set(KOS_VM_ENTROPY_ARG "")
if(KOS_TRUSTED_VM_ENTROPY)
    set(KOS_VM_ENTROPY_ARG " entropy=rdseed-vm")
endif()
set(KOS_GRUB_CONFIG "${CMAKE_CURRENT_BINARY_DIR}/grub.cfg")
configure_file("${KOS_ROOT_DIR}/arch/x86/boot/grub-cmake.cfg" "${KOS_GRUB_CONFIG}" @ONLY)

if(KOS_CI_PREBUILT_PROFILE)
    add_custom_target(ci_verified_images
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ci_image_bundle.py" verify-local
                --profile "${KOS_CI_PREBUILT_PROFILE}" --build-dir "${CMAKE_BINARY_DIR}"
        VERBATIM)
    add_dependencies(kernel_bin ci_verified_images)
    add_custom_target(iso DEPENDS ci_verified_images)
else()
add_custom_command(
    OUTPUT ${ISO_OUT}
    COMMAND ${CMAKE_COMMAND} -E rm -rf ${ISO_DIR}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${ISO_GRUB_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy ${KERNEL_BIN} ${ISO_BOOT_DIR}/mykernel.bin
    COMMAND ${CMAKE_COMMAND} -E copy "${KOS_GRUB_CONFIG}" ${ISO_GRUB_DIR}/grub.cfg
    COMMAND ${CMAKE_COMMAND} -E copy "${KOS_ROOT_DIR}/vendor/lwip/COPYING" "${ISO_DIR}/LICENSE-lwIP.txt"
    COMMAND grub-mkrescue --output=${ISO_OUT} ${ISO_DIR}
    DEPENDS kernel_bin ${KERNEL_BIN} "${KOS_GRUB_CONFIG}" "${KOS_ROOT_DIR}/vendor/lwip/COPYING"
    VERBATIM
)

add_custom_target(iso DEPENDS ${ISO_OUT})

# Optional: also copy ISO to ../output like the Makefile
add_custom_command(TARGET iso POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${KOS_ROOT_DIR}/../output
    COMMAND ${CMAKE_COMMAND} -E copy ${ISO_OUT} ${KOS_ROOT_DIR}/../output/mykernel.iso
)

endif()

# -----------------------
# QEMU helpers
# -----------------------
# QEMU's writable disk is not a build output or a target of clean.
set(DISK_IMG "${KOS_ROOT_DIR}/../disk.img")
set(KOS_ARTIFACT_DIR "${CMAKE_BINARY_DIR}/images")
set(KOS_SEED "${KOS_ARTIFACT_DIR}/kos-seed.img")
set(KOS_VFAT_FIXTURE "${KOS_ARTIFACT_DIR}/kos-vfat-fixture.img")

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
    DEPENDS iso disk-local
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
    DEPENDS iso disk-local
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
    DEPENDS iso disk-local
    USES_TERMINAL
    COMMAND ${CMAKE_COMMAND} -E echo "Serial output saved to: ${CMAKE_BINARY_DIR}/serial.log"
)

# Same as qemu-gtk but with the plain Bochs/std VGA card (no GPU acceleration,
# CPU compositor path). Useful to compare against the VMware SVGA backend.
add_custom_target(qemu-gtk-std
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga std -machine usb=off -serial file:${CMAKE_BINARY_DIR}/serial.log ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso disk-local
    USES_TERMINAL
)

add_custom_target(qemu-gtk-view
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga vmware -machine usb=off -serial file:${CMAKE_BINARY_DIR}/serial.log ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS} &
    COMMAND sleep 2
    COMMAND tail -f ${CMAKE_BINARY_DIR}/serial.log
    DEPENDS iso disk-local
    USES_TERMINAL
)

add_custom_target(qemu-usb
    COMMAND qemu-system-i386 -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga vmware -machine usb=on -device usb-kbd -device usb-mouse -serial file:${CMAKE_BINARY_DIR}/serial.log ${QEMU_NET_OPTS} ${QEMU_AUDIO_OPTS}
    DEPENDS iso disk-local
    USES_TERMINAL
    COMMAND ${CMAKE_COMMAND} -E echo "Serial output saved to: ${CMAKE_BINARY_DIR}/serial.log"
)

# Debug-focused QEMU run with verbose logging and snapshot mode (no disk writes)
add_custom_target(qemu-log
    COMMAND qemu-system-i386 -snapshot -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display gtk,gl=off,zoom-to-fit=on -vga vmware -machine usb=off -serial mon:stdio -no-reboot -no-shutdown -d guest_errors,int
    DEPENDS iso disk-local
    USES_TERMINAL
)

# Headless inbound traffic diagnostic run:
# host can connect to localhost:5555 (TCP/UDP) to force inbound packets toward guest.
add_custom_target(qemu-inbound-test
    COMMAND qemu-system-i386 -snapshot -boot d -cdrom ${ISO_OUT} -drive file=${DISK_IMG},format=raw,if=ide,index=0 -m 512 -smp ${KOS_CPUS} -accel tcg -display none -serial file:${CMAKE_BINARY_DIR}/serial-inbound.log -monitor none ${QEMU_NET_OPTS_INBOUND}
    DEPENDS iso disk-local
    USES_TERMINAL
)

# -----------------------
set(KOS_DISK_SOURCE "${KOS_ROOT_DIR}/../disk")
set(KOS_DISK_TOOL "${KOS_ROOT_DIR}/../tools/disk_image.py")
file(GLOB_RECURSE KOS_DISK_CONTENT CONFIGURE_DEPENDS
    "${KOS_DISK_SOURCE}/etc/*" "${KOS_DISK_SOURCE}/home/examples/*"
    "${KOS_DISK_SOURCE}/usr/share/desktop/*" "${KOS_DISK_SOURCE}/usr/share/sounds/*")
file(GLOB_RECURSE KOS_FIXTURE_CONTENT CONFIGURE_DEPENDS
    "${KOS_ROOT_DIR}/../tools/fixtures/vfat/*")

# The kernel embeds immutable copies of the same protected ELF files that
# seed generation installs. Make must not run their custom commands concurrently
# from kernel_objs and diskimg (or the VFAT fixture). A shared target completes
# them once; file dependencies below keep incremental rebuilds correct.
list(REMOVE_DUPLICATES KOS_DISK_SYSTEM_BIN_DEPS)
add_custom_target(system_bin_images DEPENDS ${KOS_DISK_SYSTEM_BIN_DEPS})
add_dependencies(kernel_objs system_bin_images)

if(KOS_CI_PREBUILT_PROFILE)
    add_custom_target(diskimg DEPENDS ci_verified_images)
else()
add_custom_command(
    OUTPUT "${KOS_SEED}"
    COMMAND python3 "${KOS_DISK_TOOL}" build --outdir "${KOS_ARTIFACT_DIR}"
            --source "${KOS_DISK_SOURCE}" ${KOS_DISK_SYSTEM_BIN_ARGS} --apps ${KOS_APPS}
    DEPENDS apps system_bin_images ${KOS_APP_FILES} ${KOS_DISK_SYSTEM_BIN_DEPS} ${KOS_DISK_CONTENT} "${KOS_DISK_TOOL}" "${KOS_ROOT_DIR}/../tools/system_bin.py" "${KOS_INCLUDE_DIR}/lib/system_bin_manifest.inc" "${CMAKE_CURRENT_LIST_FILE}"
    COMMENT "Building a new FAT32 template (no changes to disk.img)"
    VERBATIM)
add_custom_target(diskimg DEPENDS "${KOS_SEED}")

endif()

add_custom_command(
    OUTPUT "${KOS_VFAT_FIXTURE}"
    COMMAND python3 "${KOS_DISK_TOOL}" build --outdir "${KOS_ARTIFACT_DIR}"
            --source "${KOS_DISK_SOURCE}" --fixture ${KOS_DISK_SYSTEM_BIN_ARGS} --apps ${KOS_APPS}
    DEPENDS apps system_bin_images ${KOS_APP_FILES} ${KOS_DISK_SYSTEM_BIN_DEPS} ${KOS_DISK_CONTENT} ${KOS_FIXTURE_CONTENT} "${KOS_DISK_TOOL}" "${KOS_ROOT_DIR}/../tools/system_bin.py" "${KOS_INCLUDE_DIR}/lib/system_bin_manifest.inc" "${CMAKE_CURRENT_LIST_FILE}"
    COMMENT "Building an isolated VFAT test disk"
    VERBATIM)
add_custom_target(diskimg-vfat-fixture DEPENDS "${KOS_VFAT_FIXTURE}")

add_custom_target(vfat-image-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/vfat_image_test.py"
            "${ISO_OUT}" "${KOS_SEED}" "${KOS_VFAT_FIXTURE}"
    DEPENDS iso diskimg diskimg-vfat-fixture
    USES_TERMINAL
    VERBATIM)

if(KOS_VFAT_READ_TEST)
    add_custom_target(vfat-roundtrip-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/vfat_kcc_test.py" "${ISO_OUT}"
        COMMAND bash "${KOS_ROOT_DIR}/../tools/vfat_read_test.sh" "${ISO_OUT}"
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/vfat_shell_test.py" "${ISO_OUT}"
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/vfat_explorer_test.py" "${ISO_OUT}"
        DEPENDS vfat-image-test
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_PAGING_TEST)
    add_custom_target(ring3-paging-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}"
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_TSS_TEST)
    add_custom_target(ring3-tss-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --tss
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_CONTEXT_TEST)
    add_custom_target(ring3-context-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --context
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_FAULT_TEST)
    add_custom_target(ring3-fault-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --fault
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_UACCESS_TEST)
    add_custom_target(ring3-uaccess-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --uaccess
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_SYSCALL_TEST)
    add_custom_target(ring3-syscall-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --syscall
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_ELF_TEST)
    add_custom_target(ring3-elf-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --elf
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_MIGRATE_TEST)
    add_custom_target(ring3-migrate-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --migrate
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_SMP_BALANCE_TEST)
    add_custom_target(smp-balance-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/smp_balance_test.py" "${ISO_OUT}"
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
    # #326: the kernel-thread part of the regression matrix, 3 runs per CPU count
    add_custom_target(smp-matrix
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/smp_matrix.py" "${ISO_OUT}" --kernel-only
                --out "${CMAKE_BINARY_DIR}/smp-matrix"
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_SMP_TEST)
    add_custom_target(ring3-smp-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --smp
        DEPENDS iso
        USES_TERMINAL
        VERBATIM)
endif()

if(KOS_RING3_PROCESS_TEST)
    add_custom_target(ring3-process-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_paging_test.py" "${ISO_OUT}" --proc "${KOS_SEED}"
        DEPENDS iso diskimg
        USES_TERMINAL
        VERBATIM)
endif()

add_custom_target(ring3-runuser-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg
    USES_TERMINAL
    VERBATIM)

add_custom_target(ring3-policy-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --policy "${KOS_USER_HELLO_ELF}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-monitor-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --monitor
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-memtest-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --memtest
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-fputest-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --fputest
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-smpbench-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --smpbench
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-hardware-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --hardware
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-ping-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --ping
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-traceroute-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --traceroute
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/shell_scrollback_test.py" "${ISO_OUT}" "${KOS_SEED}" --route-map
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-power-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_power_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-console-examples-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --examples
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/shell_scrollback_test.py" "${ISO_OUT}" "${KOS_SEED}" --console-demo
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-player-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_player_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL
)
add_custom_target(ring3-audio-apps-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_audio_apps_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL
)
add_custom_target(ring3-graphics-demos-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_graphics_demos_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-browser-offline-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/browser_offline_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# KOs Browser's memory, CPU and latency budgets (#173, kernel/docs/browser-maintenance.md)
add_custom_target(ring3-browser-budget-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/browser_budget_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-help-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_help_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(hwinfo-disk-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/hwinfo_disk_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
# Ring 3 inventory with redaction: root with and without the explicit request,
# the ordinary account denied (#333)
add_custom_target(hwinfo-inventory-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/hwinfo_inventory_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
# lshw with the hardware inventory in the text console: views, JSON, root-only serials (#335)
add_custom_target(hwinfo-lshw-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/hwinfo_lshw_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
# System Info's Hardware tab on the desktop: views, hidden identifiers, copy and paste (#334)
add_custom_target(hwinfo-tab-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/hwinfo_tab_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
add_custom_target(hwinfo-pci-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/hwinfo_pci_test.py" "${ISO_OUT}"
    DEPENDS iso USES_TERMINAL VERBATIM)
# The whole hardware inventory validation matrix: host tests and every QEMU
# scenario above, one report in build/hwinfo-matrix (#336)
add_custom_target(hwinfo-matrix
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/hwinfo_matrix.py" --build "${CMAKE_BINARY_DIR}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-kcurses-top-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_kcurses_top_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-top-panel-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/shell_scrollback_test.py" "${ISO_OUT}" "${KOS_SEED}" --top-panel
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-hardware-diagnostics-test
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_C_COMPILER}" -std=c11 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/hda_tone_test.c" -o "${CMAKE_CURRENT_BINARY_DIR}/hda-tone-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/hda-tone-test"
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_hardware_diagnostics_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# 1-vCPU HDA coverage; the full matrix remains mandatory at 4 vCPU.
add_custom_target(ring3-hda-audio-quick-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_hardware_diagnostics_test.py" "${ISO_OUT}" "${KOS_SEED}" text protected hda
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_hardware_diagnostics_test.py" "${ISO_OUT}" "${KOS_SEED}" text protected absent
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_hardware_diagnostics_test.py" "${ISO_OUT}" "${KOS_SEED}" text protected capture
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The clocks' zone detected at boot: the host's, a chosen one, an unknown one
add_custom_target(ring3-time-zone-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/time_zone_detect_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# ipinfo's report in its own window (graphical) and a kcurses panel (text)
add_custom_target(ring3-ipinfo-view-test
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_C_COMPILER}" -std=c11 -Wall -Wextra -Werror -I "${KOS_ROOT_DIR}/user"
            "${KOS_ROOT_DIR}/../tools/tests/ipinfo_view_test.c" "${KOS_ROOT_DIR}/user/ipinfo_view.c"
            -o "${CMAKE_CURRENT_BINARY_DIR}/ipinfo-view-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/ipinfo-view-test"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ipinfo_view_qemu_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-pipe-bin-test
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_CXX_COMPILER}" -std=c++17 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/pipe_catalog_test.cpp" -o "${CMAKE_CURRENT_BINARY_DIR}/pipe-catalog-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/pipe-catalog-test"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_pipe_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-mqueue-bin-test
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_CXX_COMPILER}" -std=c++17 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/mqueue_catalog_test.cpp" -o "${CMAKE_CURRENT_BINARY_DIR}/mqueue-catalog-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/mqueue-catalog-test"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_mqueue_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-mqueue-payload-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_mqueue_payload_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-account-admin-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_account_admin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-whoami-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_whoami_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(hwinfo-smbios-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/hwinfo_smbios_test.py" "${ISO_OUT}"
    DEPENDS iso USES_TERMINAL VERBATIM)

# logs: the system log in its own window (graphical) and a kcurses panel (text)
add_custom_target(ring3-logs-view-test
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_C_COMPILER}" -std=c11 -Wall -Wextra -Werror -I "${KOS_ROOT_DIR}/user"
            "${KOS_ROOT_DIR}/../tools/tests/logs_view_test.c" "${KOS_ROOT_DIR}/user/logs_view.c"
            -o "${CMAKE_CURRENT_BINARY_DIR}/logs-view-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/logs-view-test"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/logs_view_qemu_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-sshd-catalog-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}"
            --sshd-catalog "${CMAKE_BINARY_DIR}/mykernel.bin"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-clear-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --clear-shell
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/shell_scrollback_test.py" "${ISO_OUT}" "${KOS_SEED}" --clear-shell
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

if(KOS_E1000_TX_TEST)
    add_custom_target(e1000-tx-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/e1000_tx_test.py" "${ISO_OUT}"
        DEPENDS iso USES_TERMINAL VERBATIM)
endif()

if(KOS_E1000_RX_TEST)
    add_custom_target(e1000-rx-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/e1000_rx_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

add_custom_target(mac-dhcp-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/mac_dhcp_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

if(KOS_E1000_RECOVERY_TEST)
    add_custom_target(e1000-recovery-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/e1000_recovery_test.py" "${ISO_OUT}" "${KOS_SEED}"
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/mac_dhcp_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_TCP_MEMORY_TEST)
    add_custom_target(tcp-lwip-memory-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tcp_lwip_test.py" "${ISO_OUT}" "${KOS_SEED}" --memory
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_TCP_LWIP_TEST)
    add_custom_target(tcp-lwip-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/tcp_lwip_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_USER_PORTCHECK)
    add_custom_target(portcheck-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/portcheck_qemu_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    # The web server's listener (#615): policy and server mailbox on the
    # host, then loopback, two LAN clients, Ctrl+C and user limits in QEMU
    add_custom_target(webserver-listen-test
        COMMAND ${KOS_HOST_COMPILE} "${CMAKE_CXX_COMPILER}" -std=c++17 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}"
                "${KOS_ROOT_DIR}/../tools/tests/tcp_server_policy_test.cpp" -o "${CMAKE_CURRENT_BINARY_DIR}/tcp-server-policy-test"
        COMMAND "${CMAKE_CURRENT_BINARY_DIR}/tcp-server-policy-test"
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/webserver_listen_qemu_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    # The read-only static site (#617): root rules on the host, then the
    # site byte for byte, every refused path and 0 disk changes in QEMU
    add_custom_target(webserver-static-test
        COMMAND ${KOS_HOST_COMPILE} "${CMAKE_CXX_COMPILER}" -std=c++17 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}"
                "${KOS_ROOT_DIR}/../tools/tests/web_root_policy_test.cpp" -o "${CMAKE_CURRENT_BINARY_DIR}/web-root-policy-test"
        COMMAND "${CMAKE_CURRENT_BINARY_DIR}/web-root-policy-test"
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/webserver_static_qemu_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    # The connection service (#618): concurrent downloads against a reference
    # server, 503 when full, deadlines, resets, Ctrl+C and a clean stop in QEMU
    add_custom_target(webserver-async-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/webserver_async_qemu_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    # HTTPS (#619): TLS 1.3 with laboratory credentials against OpenSSL, curl
    # and Python's ssl in QEMU; the host test builds Mbed TLS natively with
    # the server profile and adds the cases QEMU cannot give (no entropy...)
    add_custom_target(webserver-tls-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/webserver_tls_qemu_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    add_custom_target(webserver-tls-host-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/webserver_tls_host_test.py" "${KOS_TLS_ARCHIVE}"
        USES_TERMINAL VERBATIM)
    # The protected certificate store (#620): import, refusals, access, replacement, reload
    add_custom_target(webserver-certstore-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/webserver_certstore_qemu_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
elseif(KOS_USER_NET_WEB)
    add_custom_target(ring3-net-web-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_net_app_test.py" "${ISO_OUT}" "${KOS_SEED}" --web
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    add_custom_target(ring3-tcp-web-gui-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_client_app_test.py" "${ISO_OUT}" "${KOS_SEED}" --web
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
elseif(KOS_USER_NET_PRIVATE)
    add_custom_target(ring3-net-app-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_net_app_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()
if(KOS_USER_DNS_PRIVATE)
    add_custom_target(ring3-dns-app-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_dns_app_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_RING3_DNS_TEST)
    if(KOS_RING3_DNS_SEEDED_TEST)
        add_custom_target(ring3-browser-dns-test
            COMMAND ${KOS_HOST_COMPILE} "${CMAKE_CXX_COMPILER}" -std=c++17 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/ata_transfer_policy_test.cpp" -o "${CMAKE_CURRENT_BINARY_DIR}/ata-transfer-policy-test"
            COMMAND "${CMAKE_CURRENT_BINARY_DIR}/ata-transfer-policy-test"
            COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_dns_seed_test.py" "${ISO_OUT}" "${KOS_SEED}"
            DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    else()
        add_custom_target(ring3-browser-dns-test
            COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --user-dns
            DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    endif()
endif()

if(KOS_TCP_SS_TEST AND KOS_TCP_SERVER_TEST)
    add_custom_target(tcp-ss-inventory-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tcp_ss_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
elseif(KOS_TCP_SS_TEST AND KOS_RING3_TCP_TEST AND NOT KOS_RING3_PASSIVE_TEST)
    add_custom_target(tcp-user-ss-inventory-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_test.py" "${ISO_OUT}" "${KOS_SEED}" --ss
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_TCP_SERVER_TEST)
    add_custom_target(tcp-server-ipv4-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tcp_server_ipv4_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_USER_TCP_CLIENT)
    add_custom_target(ring3-tcp-client-app-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_client_app_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()
if(KOS_USER_TCP_E1000)
    add_custom_target(ring3-tcp-e1000-app-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_e1000_app_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()
if(KOS_USER_TCP_LOCAL)
    add_custom_target(ring3-tcp-local-app-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_local_app_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()
if(KOS_RING3_PASSIVE_TEST)
    if(KOS_RING3_LOOPBACK_PAIR_TEST)
        if(KOS_RING3_TCP_MEMORY_TEST)
            add_custom_target(ring3-tcp-loopback-pair-memory-test
                COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_passive_test.py" "${ISO_OUT}" "${KOS_SEED}" --pair-memory
                DEPENDS iso diskimg USES_TERMINAL VERBATIM)
        else()
            add_custom_target(ring3-tcp-loopback-pair-test
                COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_passive_test.py" "${ISO_OUT}" "${KOS_SEED}" --pair
                DEPENDS iso diskimg USES_TERMINAL VERBATIM)
        endif()
    elseif(KOS_RING3_LOOPBACK_TEST)
        add_custom_target(ring3-tcp-loopback-test
            COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_passive_test.py" "${ISO_OUT}" "${KOS_SEED}" --loopback
            DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    elseif(KOS_TCP_SS_TEST)
        add_custom_target(tcp-incoming-ss-test
            COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_passive_test.py" "${ISO_OUT}" "${KOS_SEED}" --ss
            DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    else()
        add_custom_target(ring3-tcp-passive-test
            COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_passive_test.py" "${ISO_OUT}" "${KOS_SEED}"
            DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    endif()
elseif(KOS_TCP_PASSIVE_TEST)
    add_custom_target(tcp-passive-mailbox-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tcp_passive_mailbox_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
elseif(KOS_RING3_TCP_TEST)
    add_custom_target(ring3-tcp-live-exit-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_live_exit_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
    add_custom_target(ring3-browser-tcp-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
elseif(KOS_TCP_MAILBOX_TEST)
    add_custom_target(tcp-mailbox-worker-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tcp_lwip_test.py" "${ISO_OUT}" "${KOS_SEED}" --mailbox
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_RING3_TCP_TEST AND NOT KOS_TCP_PASSIVE_TEST)
    add_custom_target(ring3-tcp-gui-progress-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_tcp_gui_progress_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_RING3_DNS_TEST)
    add_custom_target(ring3-dns-gui-progress-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/ring3_trace_fixture_cleanup_test.py"
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_dns_gui_progress_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

add_custom_target(ring3-net-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --net
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-user-io-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_test.py" "${ISO_OUT}" "${KOS_SEED}" --io
    DEPENDS iso diskimg
    USES_TERMINAL
    VERBATIM)

add_custom_target(user-home-terminal-test
    COMMAND ${KOS_HOST_COMPILE} c++ -std=c++17 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}"
            "${KOS_ROOT_DIR}/../tools/tests/user_home_path_test.cpp" -o "${CMAKE_BINARY_DIR}/user-home-path-unit"
    COMMAND "${CMAKE_BINARY_DIR}/user-home-path-unit"
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/user_home_terminal_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(terminal-tabs-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/shell_scrollback_test.py" "${ISO_OUT}" "${KOS_SEED}" --tabs
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(shell-scrollback-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/shell_scrollback_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# Up and Down at the shells' prompts (kernel/docs/shell_history.md)
add_custom_target(shell-history-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/shell_history_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The keyboard's layout: ES by default, the taskbar's button, saved on the
# disk (kernel/docs/keyboard.md)
add_custom_target(keyboard-layout-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/keyboard_layout_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The numeric keypad: digits with Num Lock on, navigation with it off
# (kernel/docs/keyboard.md#the-numeric-keypad)
add_custom_target(keyboard-numpad-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/keyboard_numpad_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The applications menu: search, log out with a program open, restart
# (kernel/docs/desktop_apps.md)
add_custom_target(start-menu-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/start_menu_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(context-menu-test
    COMMAND ${KOS_HOST_COMPILE} cc -std=c11 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}"
            "${KOS_ROOT_DIR}/../tools/tests/context_menu_test.c" -o "${CMAKE_BINARY_DIR}/context-menu-unit"
    COMMAND "${CMAKE_BINARY_DIR}/context-menu-unit"
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/context_menu_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg
    USES_TERMINAL
    VERBATIM)

add_custom_target(ide-project-wizard-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ide_project_wizard_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg
    USES_TERMINAL
    VERBATIM)

add_custom_target(ring3-kcc-ide-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_kcc_ide_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg
    USES_TERMINAL
    VERBATIM)

add_custom_target(ring3-kcc-bin-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_kcc_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg
    USES_TERMINAL
    VERBATIM)

add_custom_target(ring3-runuser-bin-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_runuser_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg
    USES_TERMINAL
    VERBATIM)

add_custom_target(ring3-process-bin-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_process_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-process-control-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_process_control_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-sleep-yield-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_sleep_yield_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-net-diag-bin-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_net_diag_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

if(KOS_NATIVE_QUEUE_DESKTOP_TEST)
    add_custom_target(native-queue-desktop-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/native_queue_desktop_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

add_custom_target(ring3-gpu-scene-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_gpu_scene_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL
    VERBATIM)
add_custom_target(ring3-cube3d-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_cube3d_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
add_custom_target(native-iommu-firmware-test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_native_iommu_firmware.cpp
            -o ${CMAKE_BINARY_DIR}/native_iommu_firmware_fixture
    COMMAND ${CMAKE_BINARY_DIR}/native_iommu_firmware_fixture
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/native_iommu_qemu_test.py" "${CMAKE_BINARY_DIR}/native_iommu_firmware_fixture"
    USES_TERMINAL VERBATIM)
add_custom_target(ring3-gpu-bin-test
    # The kernel is present in both local builds and verified CI consumers.
    # Check the embedded ELF actually shipped, not an intermediate build file.
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/cube3d_link_test.py" "${CMAKE_NM}" "${KERNEL_BIN}"
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_nvidia_tu116_probe.cpp
            -o ${CMAKE_BINARY_DIR}/nvidia_tu116_probe_test
    COMMAND ${CMAKE_BINARY_DIR}/nvidia_tu116_probe_test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/nvidia_gsp_preflight_test.py"
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_native_pci.cpp
            -o ${CMAKE_BINARY_DIR}/native_pci_test
    COMMAND ${CMAKE_BINARY_DIR}/native_pci_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_native_pci_bridge.cpp
            -o ${CMAKE_BINARY_DIR}/native_pci_bridge_test
    COMMAND ${CMAKE_BINARY_DIR}/native_pci_bridge_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_boot_memory_map.cpp
            -o ${CMAKE_BINARY_DIR}/boot_memory_map_test
    COMMAND ${CMAKE_BINARY_DIR}/boot_memory_map_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_native_dma.cpp
            -o ${CMAKE_BINARY_DIR}/native_dma_test
    COMMAND ${CMAKE_BINARY_DIR}/native_dma_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_native_iommu_firmware.cpp
            -o ${CMAKE_BINARY_DIR}/native_iommu_firmware_test
    COMMAND ${CMAKE_BINARY_DIR}/native_iommu_firmware_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_native_queue.cpp
            -o ${CMAKE_BINARY_DIR}/native_queue_test
    COMMAND ${CMAKE_BINARY_DIR}/native_queue_test
    COMMAND ${KOS_HOST_COMPILE} c++ ${HDA_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/virtio/test_native_channel.cpp
            -o ${CMAKE_BINARY_DIR}/native_channel_test
    COMMAND ${CMAKE_BINARY_DIR}/native_channel_test
    COMMAND ${KOS_HOST_COMPILE} cc ${GFX3D_TEST_FLAGS} ${KOS_ROOT_DIR}/tests/gfx3d/native_scene_reference.c ${GFX3D_SOURCES}
            -o ${CMAKE_BINARY_DIR}/native_scene_reference
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/native_scene_compare_test.py" "${CMAKE_BINARY_DIR}/native_scene_reference"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/gpu_serial_sync_test.py"
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_C_COMPILER}" -std=c11 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/gpu_bin_test.c" -o "${CMAKE_CURRENT_BINARY_DIR}/gpu-bin-command-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/gpu-bin-command-test"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_gpu_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_C_COMPILER}" -std=c11 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/gpu_compute_command_test.c" -o "${CMAKE_CURRENT_BINARY_DIR}/gpu-compute-command-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/gpu-compute-command-test"
    DEPENDS iso diskimg USES_TERMINAL
    VERBATIM)
# Optional actual secondary-bus fixture; host bridge contract runs in the
# normal GPU binary matrix without adding a separate CI image profile.
add_custom_target(native-pci-bridge-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/native_pci_bridge_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
add_custom_target(ring3-presentation-bin-test
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_C_COMPILER}" -std=c11 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/graphics_control_test.c" -o "${CMAKE_CURRENT_BINARY_DIR}/graphics-control-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/graphics-control-test"
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_C_COMPILER}" -std=c11 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/mouse_control_test.c" -o "${CMAKE_CURRENT_BINARY_DIR}/mouse-control-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/mouse-control-test"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/presentation_logo_test.py"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_presentation_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# Full focused compute diagnostics are also available independently; routine CI
# exercises compute inside the existing GPU inventory/triangle boots.
add_custom_target(ring3-gpu-compute-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_gpu_compute_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
add_custom_target(ring3-cpu-admin-test
    COMMAND ${KOS_HOST_COMPILE} "${CMAKE_C_COMPILER}" -std=c11 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" "${KOS_ROOT_DIR}/../tools/tests/cpu_admin_command_test.c" -o "${CMAKE_CURRENT_BINARY_DIR}/cpu-admin-command-test"
    COMMAND "${CMAKE_CURRENT_BINARY_DIR}/cpu-admin-command-test"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_cpu_admin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL
    VERBATIM)
add_custom_target(ring3-cpumodel-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_cpumodel_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg
    VERBATIM)
add_custom_target(ring3-cpuload-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/cpuload_windows_test.py"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/ring3_cpuload_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(ring3-cpustat-bin-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_cpustat_bin_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

if(KOS_RING3_KCC_TEST)
    add_custom_target(ring3-faro-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_faro_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL
    )
    add_custom_target(ring3-kcc-graphics-test
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_kcc_ide_test.py" "${ISO_OUT}" "${KOS_SEED}" --graphical
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

if(KOS_RING3_MEDIA_TEST)
    add_custom_target(ring3-media-test
        COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/media_serial_sync_test.py"
        COMMAND python3 "${KOS_ROOT_DIR}/../tools/ring3_media_test.py" "${ISO_OUT}" "${KOS_SEED}"
        DEPENDS iso diskimg USES_TERMINAL VERBATIM)
endif()

# cube3d on the CPU, on llvmpipe and on the host's GPU, with a host-side
# check of who drew (kernel/docs/virtio_gpu.md#host-gpu-or-host-cpu)
add_custom_target(gpu-profile
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/gpu_profile.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# Matrix products on the virtual GPU and the CPU (kernel/docs/gpu_compute.md)
add_custom_target(gpu-compute-profile
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/gpu_compute_profile.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# Model files on the virtual GPU against the CPU, and the boot check (#277, kernel/docs/gpu_compute.md)
add_custom_target(gpu-model-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/gpu_model_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# GPU or CPU for the adaptive service's model file (#278, kernel/docs/cpu_adaptive.md#gpu-or-cpu)
add_custom_target(gpu-cpu-choice-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/gpu_cpu_choice_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# Inference on the virtual GPU against the CPU: CPU, RAM, device memory and the
# desktop (#280, kernel/docs/gpu_validation.md). About an hour; the long run is
# `tools/gpu_validation.py ISO SEED --long 30`
add_custom_target(gpu-validation
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/gpu_validation.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The desktop and cube3d while the virtual GPU computes (kernel/docs/gpu_compute.md)
add_custom_target(gpu-async-latency
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/gpu_async_latency.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The background CPU quota in QEMU: rules, limit, lapse (kernel/docs/cpu_quota.md)
add_custom_target(cpu-quota-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_quota_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The adaptive CPU service in QEMU: observing changes nothing (kernel/docs/cpu_adaptive.md)
add_custom_target(cpu-adaptive-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_adaptive_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The adaptive service's experiences on disk (#474): four boots on a kept disk
add_custom_target(cpu-experience-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_experience_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# Training the model inside KOs, on made-up experiences (#476)
add_custom_target(cpu-learn-train-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_learn_train_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The learning in the NeuralNet tile, read back from screenshots (#479)
add_custom_target(cpu-dock-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_dock_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The shadow evaluation: who has the quota, the rule or the model (#478)
add_custom_target(cpu-shadow-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_shadow_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The learning series under long real use, with cuts and reboots (#480,
# kernel/docs/cpu_soak.md). Four hours; the results stay in build/cpu-soak
add_custom_target(cpu-soak
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_soak.py" "${ISO_OUT}" "${KOS_SEED}"
            "${CMAKE_BINARY_DIR}/cpu-soak" --hours 4 --compare 5
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# The learned weights on disk: kept, loaded at boot, rolled back (#477)
add_custom_target(cpu-weights-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_weights_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# KOs learns by default: the rule in charge, with tries of its own (#475)
add_custom_target(cpu-learn-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_learn_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# Its active mode: the rule in charge of the quota
add_custom_target(cpu-adaptive-active-test
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_adaptive_active_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# Model files of variable size in QEMU: self-check and loading from disk (kernel/docs/cpu_model_file.md)
add_custom_target(cpu-model-file-test
    COMMAND ${KOS_HOST_COMPILE} c++ -std=c++17 -Wall -Wextra -Werror -I "${KOS_INCLUDE_DIR}" -I "${KOS_ROOT_DIR}/user" "${KOS_ROOT_DIR}/../tools/tests/cpu_model_retry_test.cpp" -o "${CMAKE_BINARY_DIR}/cpu_model_retry_test"
    COMMAND "${CMAKE_BINARY_DIR}/cpu_model_retry_test"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/tests/cpu_serial_sync_test.py"
    COMMAND python3 -B "${KOS_ROOT_DIR}/../tools/cpu_model_file_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

# CPU telemetry in QEMU: rest against a background load (kernel/docs/cpu_telemetry.md)
add_custom_target(cpu-telemetry-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/cpu_telemetry_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

add_custom_target(text-ide-project-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/text_ide_project_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg
    USES_TERMINAL
    VERBATIM)

add_custom_target(disk-local
    COMMAND python3 "${KOS_DISK_TOOL}" init "${KOS_SEED}" "${DISK_IMG}"
    DEPENDS diskimg
    VERBATIM)

# A VDI is derived from the clean template, never the existing writable disk.
find_program(KOS_VBOXMANAGE VBoxManage)
if(KOS_VBOXMANAGE)
    add_custom_target(vdi
        COMMAND "${KOS_VBOXMANAGE}" convertfromraw "${KOS_SEED}" "${KOS_ARTIFACT_DIR}/kos-seed.vdi" --format VDI
        DEPENDS diskimg VERBATIM)
else()
    add_custom_target(vdi COMMAND "${CMAKE_COMMAND}" -E echo "VBoxManage not found"
                          COMMAND "${CMAKE_COMMAND}" -E false VERBATIM)
endif()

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
add_custom_target(ring3-browser-utc-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/browser_utc_test.py" "${ISO_OUT}" "${KOS_SEED}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)

if(KOS_ENTROPY_TEST)
    set(KOS_ENTROPY_PROBE_MODE fixture)
else()
    set(KOS_ENTROPY_PROBE_MODE production)
endif()
add_custom_target(ring3-browser-entropy-test
    COMMAND python3 "${KOS_ROOT_DIR}/../tools/browser_entropy_test.py" "${ISO_OUT}" "${KOS_SEED}" "${KOS_ENTROPY_PROBE_MODE}"
    DEPENDS iso diskimg USES_TERMINAL VERBATIM)
