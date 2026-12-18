#pragma once
#include <audio/audio_kernel.hpp>
#include <lib/user_elf.hpp>
#include <lib/serial.hpp>
#include <process/scheduler.hpp>
#include <process/thread_manager.hpp>
#include <services/user_service.hpp>
#include <ui/app_gfx.hpp>

extern "C" const uint8_t kos_media_user_begin[], kos_media_user_end[];

namespace {
using namespace kos::process;
uint32_t StartMediaProbe(const char* mode) {
    kos::lib::UserElf elf;
    const char* args[] = {"media-probe", mode};
    const auto size = static_cast<uint32_t>(kos_media_user_end - kos_media_user_begin);
    if (elf.Prepare(kos_media_user_begin, size, 2, args) != kos::lib::UserElfResult::Ok) return 0;
    UserProcessContext context;
    const auto* user = kos::services::GetUserService()->CurrentUser();
    if (!user) return 0;
    context.uid = user->uid;
    context.gid = user->gid;
    return elf.Start("media-probe", true, 0, &context);
}
bool WaitMediaProbe(uint32_t tid, ChildWait expected) {
    if (!tid) return false;
    ChildStatus status{};
    char out[kUserConsoleCapacity + 1]{};
    const auto result = g_scheduler->WaitUser(tid, 4000, out, sizeof(out), status);
    kos::lib::serial_write(out);
    if (result == ChildWait::TimedOut) g_scheduler->KillTask(tid);
    const uint32_t expected_code = expected == ChildWait::Faulted ? 6u : 0u;
    if (result != expected || status.code != expected_code) {
        const char* digits = "0123456789abcdef";
        char message[] = "ring3-media: unexpected child result (kind=0x00, status=0x00)\n";
        char* field = message;
        while (*field && *field != 'x') ++field;
        if (*field) {
            const auto v = static_cast<uint32_t>(result);
            field[1] = digits[(v >> 4) & 15u];
            field[2] = digits[v & 15u];
            field += 3;
        }
        while (*field && *field != 'x') ++field;
        if (*field) {
            field[1] = digits[(status.code >> 4) & 15u];
            field[2] = digits[status.code & 15u];
        }
        kos::lib::serial_write(message);
        return false;
    }
    if (expected == ChildWait::Faulted)
        kos::lib::serial_write("ring3-media: user exception 6 reaped\n");
    return true;
}
bool CheckMediaCleanup() {
    // Compositor destruction is asynchronous; wait for its next ticks.
    for (uint32_t i = 0; i < 250; ++i) {
        if (!kos::ui::appgfx::OpenCount() && !kos::audio::GetSummary().streams) return true;
        SchedulerAPI::SleepThread(5);
    }
    return false;
}
void MediaProbeThread() {
    while (!kos::services::GetUserService() || !kos::services::GetUserService()->CurrentUser())
        SchedulerAPI::SleepThread(20);
    const auto owner = StartMediaProbe("owner");
    const auto peer = StartMediaProbe("peer");
    if (WaitMediaProbe(peer, ChildWait::Exited) &&
        WaitMediaProbe(owner, ChildWait::Exited) && CheckMediaCleanup() &&
        WaitMediaProbe(StartMediaProbe("fault"), ChildWait::Faulted) && CheckMediaCleanup())
        kos::lib::serial_write("ring3-media: PASS (exit and fault cleanup)\n");
    else
        kos::lib::serial_write("ring3-media: FAIL\n");
}
void StartRing3MediaProbe() {
    (void)ThreadManagerAPI::CreateSystemThread((void*)MediaProbeThread, THREAD_SYSTEM_SERVICE,
                                              16384, PRIORITY_NORMAL, "ring3-media");
}
}
