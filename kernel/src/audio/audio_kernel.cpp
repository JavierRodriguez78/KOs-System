// Kernel side of the audio service (#34, mixing #35): Platform and Backend
// for the real machine, the audiod thread, and the syscall table entries.

#include <audio/audio_kernel.hpp>
#include <audio/audio_service.hpp>
#include <drivers/audio/hda/hda_driver.hpp>
#include <drivers/audio/hda/hda_stream.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <process/scheduler.hpp>
#include <process/thread_manager.hpp>
#include <memory/heap.hpp>
#include <console/logger.hpp>
#include <net/netstack.hpp>

using kos::drivers::audio::hda::HdaDriver;
using kos::console::Logger;
namespace smp = kos::arch::x86::smp;

namespace kos { namespace audio {

namespace {

inline uint32_t Exchange(volatile uint32_t* p, uint32_t v) {
    asm volatile("xchgl %0, %1" : "+r"(v), "+m"(*p) :: "memory");
    return v;
}

class KernelPlatform final : public Platform {
public:
    constexpr KernelPlatform() : lock_{}, hw_(0) {}
    uint32_t Owner() override {
        auto* sch = kos::process::g_scheduler;
        auto* t = sch ? sch->GetCurrentTask() : nullptr;
        return t ? t->page_dir : 0;
    }
    uint32_t NowMs() override { return (uint32_t)(kos::net::stack::NowUs() / 1000); }
    void Sleep(uint32_t ms) override { kos::process::SchedulerAPI::SleepThread(ms); }
    uint32_t Lock() override { return smp::SpinLockIrqSave(lock_); }
    void Unlock(uint32_t t) override { smp::SpinUnlockIrqRestore(lock_, t); }
    // Held for a pump step or a stop; codec commands run under it, so it sleeps
    void LockHw() override { while (Exchange(&hw_, 1u) != 0) kos::process::SchedulerAPI::SleepThread(1); }
    void UnlockHw() override { Exchange(&hw_, 0u); }
    void* Alloc(uint32_t bytes) override { return kos::memory::Heap::Alloc(bytes, 16); }
    void Free(void* p) override { kos::memory::Heap::Free(p); }
    void Log(const char* line) override { Logger::Log(line); }
private:
    smp::SpinLock lock_;
    volatile uint32_t hw_;
};

class HdaBackend final : public Backend {
public:
    constexpr HdaBackend() : open_(false) {}
    bool Describe(Device* d) override {
        const auto* p = HdaDriver::Output();
        if (!p) return false;
        d->rate = p->rate;
        d->period_frames = kos::drivers::audio::hda::kPeriodFrames;
        d->ring_frames = HdaDriver::OutputRingFrames();
        d->name = "Intel HDA analog out";
        return true;
    }
    bool Open() override {
        if (!HdaDriver::OutputClaim()) return false;          // internal driver self-test is playing
        if (!HdaDriver::OutputOpen()) { HdaDriver::OutputRelease(); return false; }
        open_ = true;
        return true;
    }
    uint32_t Free() override { return HdaDriver::OutputFree(); }
    uint32_t Write(const int16_t* st, uint32_t frames) override { return HdaDriver::OutputWriteNow(st, frames); }
    bool Start() override { return HdaDriver::OutputStart(); }
    void EndOfData() override { HdaDriver::OutputEndOfData(); }
    bool Drained() override { return HdaDriver::OutputDrained(); }
    uint32_t Unplayed() override { return HdaDriver::OutputUnplayed(); }
    uint32_t Rewind(uint32_t keep, uint32_t max) override { return HdaDriver::OutputRewind(keep, max); }
    bool Failed() override { return HdaDriver::OutputFailed(); }
    void Close() override {
        if (!open_) return;
        const auto r = HdaDriver::OutputClose();
        if (r == kos::drivers::audio::hda::StopResult::NotStopped)
            Logger::Log("audio: the DMA engine did not stop; its ring stays allocated");
        HdaDriver::OutputRelease();
        open_ = false;
    }
private:
    bool open_;
};

KernelPlatform g_platform;
HdaBackend g_backend;
Service g_service;
bool g_ready = false;
bool g_running = false;

void Ready() {
    if (!g_ready) { g_service.Init(g_platform, g_backend); g_ready = true; }
}

void AudiodThread() {
    for (;;) kos::process::SchedulerAPI::SleepThread(g_service.Pump());
}

} // namespace

void StartService() {
    Ready();
    if (!HdaDriver::Output()) {
        Logger::Log("audio: no output device; programs see 0 devices");
        return;
    }
    const uint32_t tid = kos::process::ThreadManagerAPI::CreateSystemThread(
        (void*)AudiodThread, kos::process::THREAD_SYSTEM_SERVICE, 16 * 1024,
        kos::process::PRIORITY_HIGH, "audiod");
    g_running = tid != 0;
    Logger::Log(tid ? "audio: service started (audiod)" : "audio: cannot start the audiod thread");
}

void ProcessExit(uint32_t pd) {
    if (g_ready && pd) g_service.ProcessExit(pd);
}

Summary GetSummary() {
    Ready();
    Summary s{g_running, g_service.OpenStreams(), KOS_AUDIO_VOLUME_UNITY, false};
    uint32_t muted = 0;
    if (g_service.GetMasterVolume(KOS_AUDIO_DEFAULT_DEVICE, &s.master_volume, &muted) != KOS_AUDIO_OK)
        s.master_volume = KOS_AUDIO_VOLUME_UNITY;
    s.master_muted = muted != 0;
    return s;
}

namespace api {
int32_t DeviceCount() { Ready(); return g_service.DeviceCount(); }
int32_t DeviceInfo(uint32_t i, kos_audio_device_info_t* out) { Ready(); return g_service.DeviceInfo(i, out); }
int32_t Open(const kos_audio_stream_desc_t* d, kos_audio_stream_t* out) { Ready(); return g_service.Open(d, out); }
int32_t StreamInfo(kos_audio_stream_t s, kos_audio_stream_info_t* out) { Ready(); return g_service.StreamInfo(s, out); }
int32_t Write(kos_audio_stream_t s, const void* data, uint32_t frames, uint32_t timeout_ms) { Ready(); return g_service.Write(s, data, frames, timeout_ms); }
int32_t Status(kos_audio_stream_t s, kos_audio_status_t* out) { Ready(); return g_service.Status(s, out); }
int32_t Wait(kos_audio_stream_t s, uint32_t min_free, uint32_t timeout_ms) { Ready(); return g_service.Wait(s, min_free, timeout_ms); }
int32_t Drain(kos_audio_stream_t s, uint32_t timeout_ms) { Ready(); return g_service.Drain(s, timeout_ms); }
int32_t Stop(kos_audio_stream_t s) { Ready(); return g_service.Stop(s); }
int32_t Close(kos_audio_stream_t s) { Ready(); return g_service.Close(s); }
int32_t CloseDeferred(kos_audio_stream_t s) { Ready(); return g_service.CloseDeferred(s); }
bool PlaybackAvailable() { return g_running && DeviceCount() > 0; }
int32_t SetVolume(kos_audio_stream_t s, uint32_t v, uint32_t m) { Ready(); return g_service.SetVolume(s, v, m); }
int32_t GetVolume(kos_audio_stream_t s, uint32_t* v, uint32_t* m) { Ready(); return g_service.GetVolume(s, v, m); }
int32_t SetMasterVolume(uint32_t d, uint32_t v, uint32_t m) { Ready(); return g_service.SetMasterVolume(d, v, m); }
int32_t GetMasterVolume(uint32_t d, uint32_t* v, uint32_t* m) { Ready(); return g_service.GetMasterVolume(d, v, m); }
}

}} // namespace
