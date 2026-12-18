#include <kernel/services.hpp>
#include <services/service_manager.hpp>
#include <services/banner_service.hpp>
#include <services/time_service.hpp>
#include <services/filesystem_service.hpp>
#include <services/network_manager.hpp>
#include <services/window_manager.hpp>
#include <services/service.hpp>
#include <console/logger.hpp>
#include <kernel/globals.hpp>
#include <memory/paging.hpp>
#include <lib/elfloader.hpp>
#include <lib/syscalls.hpp>
#include <process/thread_manager.hpp>
#include <application/init/service.hpp>

#ifdef KOS_VFAT_READ_TEST
#include "vfat_kernel_probe.hpp"
#endif
#ifdef KOS_RING3_PAGING_TEST
#include "ring3_paging_probe.hpp"
#endif

using namespace kos;
using namespace kos::services;
using namespace kos::fs;

namespace kos { namespace kernel {

static BannerService g_banner_service;
static TimeService g_time_service;
static NetworkManagerService g_network_service;
static kos::services::WindowManager g_window_manager;
static FilesystemService g_fs_service;
static kos::services::InitDService g_initd_service;

void RegisterAndStartServices()
{
    // Initialize syscall table so apps can call kernel functions
    sys::InitializeSyscallTable();
    // The fixed table is part of the read-only text mapping. Enable WP
    // after its boot-only writes and before starting other processors.
    memory::Paging::EnableWriteProtection();
#ifdef KOS_RING3_PAGING_TEST
    RunRing3PagingTest();
#endif
    
    // Register built-in services and start them based on configuration
    ServiceManager::Register(&g_fs_service);
    ServiceManager::Register(&g_banner_service);
    ServiceManager::Register(&g_time_service);
    ServiceManager::Register(&g_network_service);
    // Register WindowManager only if graphics mode selected
    if (kos::g_display_mode == kos::kernel::DisplayMode::Graphics) {
        ServiceManager::Register(&g_window_manager);
    }
    ServiceManager::Register(&g_initd_service);
    Logger::Log("Kernel: services registered (FS, BANNER, TIME, NETWORK, WINMAN, INITD)");
    // Apply mouse poll mode before WindowManager starts
    WindowManager::SetMousePollMode(kos::g_mouse_poll_mode);
    ServiceManager::InitAndStart();
    Logger::Log("Kernel: services started");
#ifdef KOS_VFAT_READ_TEST
    if (g_fs_ptr) RunVfatReadTest(*g_fs_ptr);
#endif
    // NOTE: Do NOT call StartManagerThread() here — multitasking is not active yet.
    // Thread creation before StartMultitasking() results in a thread that never runs.
    // StartManagerThread() is called from kernel_main.cpp after StartMultitasking().

    // If present, spawn /bin/init as the first userspace process (assign PID 1)
    if (g_fs_ptr && kos::kernel::LegacyExecutionEnabled()) {
        uint32_t pid1 = 0;
        uint32_t tid = ThreadManagerAPI::SpawnProcess("/bin/init.elf", "init", &pid1, 8192, PRIORITY_NORMAL, 0);
        if (tid) {
            Logger::LogKV("Kernel: spawned init (thread)", "ok");
            Logger::LogKV("init PID", (pid1 ? "1" : "?"));
        }
    }
}

} }
