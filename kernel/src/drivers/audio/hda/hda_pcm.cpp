// Kernel side of HDA playback (#32): DMA memory, the lock shared with the
// IRQ, the interrupt handler, the blocking PCM output used inside the
// kernel, and the "hdatone" test tone. See kernel/docs/audio_hda.md.

#include <drivers/audio/hda/hda_driver.hpp>
#include <drivers/audio/hda/hda_stream.hpp>
#include <drivers/audio/hda/hda_text.hpp>
#include <arch/x86/hardware/interrupts/interrupt_manager.hpp>
#include <arch/x86/hardware/interrupts/interrupt_handler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/heap.hpp>
#include <memory/paging.hpp>
#include <process/scheduler.hpp>
#include <console/logger.hpp>
#include <net/netstack.hpp>
#include <drivers/qemu/fw_cfg.hpp>
#include <process/thread_manager.hpp>

using namespace kos::console;
using kos::arch::x86::hardware::interrupts::InterruptManager;
using kos::arch::x86::hardware::interrupts::InterruptHandler;

namespace kos { namespace drivers { namespace audio { namespace hda {

namespace {

class KernelDma final : public DmaAllocator {
public:
    constexpr KernelDma() {}
    bool Alloc(DmaPage* p) override {
        void* mem = kos::memory::Heap::Alloc(kPageBytes, kPageBytes);
        if (!mem) return false;
        const uint32_t phys = (uint32_t)kos::memory::Paging::GetPhys((virt_addr_t)(uintptr_t)mem);
        if (!phys) { kos::memory::Heap::Free(mem); return false; }
        p->cpu = mem;
        p->phys = phys;
        return true;
    }
    void Free(const DmaPage& p) override { kos::memory::Heap::Free(p.cpu); }
};

// The IRQ may run on one CPU while the writer runs on another
class KernelLock final : public StreamLock {
public:
    constexpr KernelLock() : lock_{} {}
    uint32_t Lock() override { return kos::arch::x86::smp::SpinLockIrqSave(lock_); }
    void Unlock(uint32_t flags) override { kos::arch::x86::smp::SpinUnlockIrqRestore(lock_, flags); }
private:
    kos::arch::x86::smp::SpinLock lock_;
};

KernelDma g_dma;
KernelLock g_lock;
OutputStream g_stream;
bool g_irq_ready = false;
uint32_t g_spurious = 0;           // interrupts on our line with nothing of ours pending
constexpr uint8_t kStreamTag = 1;
constexpr uint32_t kPeriods = 8;   // 8 x 1024 frames: 170 ms at 48 kHz. Sleeps
                                   // of 2 ms take up to ~70 ms in QEMU; 4 periods were not enough
constexpr uint32_t kStallMs = 500; // running without progress this long: give up
uint32_t g_max_sleep_ms = 0;       // longest writer wait seen (scheduling latency)

class HdaIrq final : public InterruptHandler {
public:
    HdaIrq(InterruptManager* m, uint8_t vector) : InterruptHandler(m, vector) {}
    uint32_t HandleInterrupt(uint32_t esp) override {
        // Only acknowledges, updates the position and clears played periods
        if (!g_stream.HandleInterrupt()) ++g_spurious;
        return esp;
    }
};

uint32_t NowMs() { return (uint32_t)(kos::net::stack::NowUs() / 1000); }

} // namespace

// Called by Activate once a route exists: the stream's IRQ line
void HdaDriver::SetupInterrupt() {
    InterruptManager* im = Interrupts();
    const uint8_t line = Info().irq_line;
    if (!im || line == 0 || line >= 16) {
        Logger::Log("hda: no usable IRQ line: playback progress is polled");
        return;
    }
    static HdaIrq irq(im, (uint8_t)(im->HardwareInterruptOffset() + line));
    im->EnableIRQ(line);
    g_irq_ready = true;
}

namespace {
volatile uint32_t g_claimed = 0;
// Atomic test-and-set (xchg works on every x86, unlike cmpxchg on i386 builds)
inline uint32_t Exchange(volatile uint32_t* p, uint32_t v) {
    asm volatile("xchgl %0, %1" : "+r"(v), "+m"(*p) :: "memory");
    return v;
}
}

bool HdaDriver::OutputClaim() { return Exchange(&g_claimed, 1u) == 0; }
void HdaDriver::OutputRelease() { Exchange(&g_claimed, 0u); }

uint32_t HdaDriver::OutputFree() { return g_stream.FreeFrames(); }
uint32_t HdaDriver::OutputWriteNow(const int16_t* samples, uint32_t frames) { return g_stream.Write(samples, frames); }
void HdaDriver::OutputEndOfData() { g_stream.EndOfData(); }
bool HdaDriver::OutputDrained() { return g_stream.Drained(); }
uint32_t HdaDriver::OutputUnplayed() { return g_stream.UnplayedFrames(); }
uint32_t HdaDriver::OutputRewind(uint32_t keep, uint32_t max) { return g_stream.Rewind(keep, max); }
uint32_t HdaDriver::OutputRingFrames() { return kPeriods * kPeriodFrames; }
bool HdaDriver::OutputFailed() { return g_stream.State() == StreamState::Error; }

bool HdaDriver::OutputOpen() {
    const OutputPath* p = Output();
    if (!p || !Io() || !Commands()) return false;
    if (g_stream.State() != StreamState::Closed) return false;
    StreamConfig cfg{Info().caps.input_streams, kStreamTag, p->format, kPeriods};   // first output descriptor
    if (Info().caps.output_streams == 0 || !g_stream.Open(*Io(), g_dma, g_lock, cfg)) return false;
    // The DAC listens to our stream tag, channel 0
    uint32_t r;
    Commands()->Send(MakeVerb(p->codec, p->Dac(), verb::SET_CONVERTER_STREAM, (uint32_t)kStreamTag << 4), &r);
    return true;
}

namespace {

bool StartPlaying() {
    if (!g_stream.Start()) return false;
    HdaDriver::SetOutputMuted(false);
    return true;
}

// Wait for room, or the end; false when the stream makes no progress
bool WaitProgress(uint64_t* last_played, uint32_t* since_ms) {
    const uint32_t t = NowMs();
    kos::process::SchedulerAPI::SleepThread(2);
    if (NowMs() - t > g_max_sleep_ms) g_max_sleep_ms = NowMs() - t;
    const StreamStats st = g_stream.Stats();
    if (st.played_frames != *last_played) { *last_played = st.played_frames; *since_ms = NowMs(); return true; }
    return NowMs() - *since_ms < kStallMs;
}

} // namespace

bool HdaDriver::OutputStart() { return StartPlaying(); }

uint32_t HdaDriver::OutputWrite(const int16_t* samples, uint32_t frames) {
    uint32_t done = 0;
    uint64_t last = g_stream.Stats().played_frames;
    uint32_t since = NowMs();
    while (done < frames) {
        if (g_stream.State() != StreamState::Ready && g_stream.State() != StreamState::Running) break;
        const uint32_t n = g_stream.Write(samples + 2 * done, frames - done);
        done += n;
        if (done == frames) break;
        // Ring full: start on the first fill, otherwise wait for the hardware
        if (g_stream.State() == StreamState::Ready) { if (!StartPlaying()) break; continue; }
        if (!WaitProgress(&last, &since)) break;
    }
    return done;
}

bool HdaDriver::OutputDrain() {
    if (g_stream.State() == StreamState::Ready && !StartPlaying()) return false;
    g_stream.EndOfData();
    uint64_t last = g_stream.Stats().played_frames;
    uint32_t since = NowMs();
    while (!g_stream.Drained()) {
        if (g_stream.State() != StreamState::Running) return false;
        if (!WaitProgress(&last, &since)) return false;
    }
    return true;
}

StopResult HdaDriver::OutputClose() {
    if (g_stream.State() == StreamState::Closed) return StopResult::Stopped;
    SetOutputMuted(true);                     // silence first, then stop the DMA
    const StopResult r = g_stream.Close();    // frees the ring only if the engine stopped
    const OutputPath* p = Output();
    uint32_t resp;
    if (p) Commands()->Send(MakeVerb(p->codec, p->Dac(), verb::SET_CONVERTER_STREAM, 0), &resp);
    return r;
}

StreamStats HdaDriver::OutputStats() { return g_stream.Stats(); }

// ---------------------------------------------------------------- test tone

namespace {

const int16_t kSine[256] = {
    0, 294, 589, 883, 1176, 1469, 1761, 2052, 2341, 2629, 2916, 3201, 3483, 3764, 4043, 4319,
    4592, 4863, 5131, 5395, 5657, 5915, 6169, 6420, 6667, 6910, 7148, 7383, 7613, 7838, 8059, 8274,
    8485, 8691, 8891, 9087, 9276, 9460, 9638, 9811, 9978, 10138, 10293, 10441, 10583, 10719, 10848, 10971,
    11087, 11196, 11299, 11394, 11483, 11565, 11640, 11708, 11769, 11823, 11870, 11910, 11942, 11967, 11986, 11996,
    12000, 11996, 11986, 11967, 11942, 11910, 11870, 11823, 11769, 11708, 11640, 11565, 11483, 11394, 11299, 11196,
    11087, 10971, 10848, 10719, 10583, 10441, 10293, 10138, 9978, 9811, 9638, 9460, 9276, 9087, 8891, 8691,
    8485, 8274, 8059, 7838, 7613, 7383, 7148, 6910, 6667, 6420, 6169, 5915, 5657, 5395, 5131, 4863,
    4592, 4319, 4043, 3764, 3483, 3201, 2916, 2629, 2341, 2052, 1761, 1469, 1176, 883, 589, 294,
    0, -294, -589, -883, -1176, -1469, -1761, -2052, -2341, -2629, -2916, -3201, -3483, -3764, -4043, -4319,
    -4592, -4863, -5131, -5395, -5657, -5915, -6169, -6420, -6667, -6910, -7148, -7383, -7613, -7838, -8059, -8274,
    -8485, -8691, -8891, -9087, -9276, -9460, -9638, -9811, -9978, -10138, -10293, -10441, -10583, -10719, -10848, -10971,
    -11087, -11196, -11299, -11394, -11483, -11565, -11640, -11708, -11769, -11823, -11870, -11910, -11942, -11967, -11986, -11996,
    -12000, -11996, -11986, -11967, -11942, -11910, -11870, -11823, -11769, -11708, -11640, -11565, -11483, -11394, -11299, -11196,
    -11087, -10971, -10848, -10719, -10583, -10441, -10293, -10138, -9978, -9811, -9638, -9460, -9276, -9087, -8891, -8691,
    -8485, -8274, -8059, -7838, -7613, -7383, -7148, -6910, -6667, -6420, -6169, -5915, -5657, -5395, -5131, -4863,
    -4592, -4319, -4043, -3764, -3483, -3201, -2916, -2629, -2341, -2052, -1761, -1469, -1176, -883, -589, -294,
};

void Say(LineSink sink, void* ctx, const TextLine& l) { sink(ctx, l.Str()); }

} // namespace

bool HdaDriver::PlayTone(uint32_t freq, uint32_t ms, uint32_t stall_ms, LineSink sink, void* ctx) {
    const OutputPath* p = Output();
    if (!p) { sink(ctx, "hdatone: no audio output (see hdainfo)"); return false; }
    if (!OutputClaim()) { sink(ctx, "hdatone: the output is in use (a program is playing)"); return false; }
    if (!OutputOpen()) { OutputRelease(); sink(ctx, "hdatone: cannot open the output stream"); return false; }
    const uint32_t rate = p->rate;
    const uint32_t total = (uint32_t)((uint64_t)rate * ms / 1000);
    const uint32_t inc = (uint32_t)(((uint64_t)freq << 32) / rate);   // phase step, 2^32 = one cycle
    uint32_t phase = 0, written = 0;
    g_max_sleep_ms = 0;
    bool stalled = false;
    int16_t buf[2 * 256];
    const uint32_t t0 = NowMs();
    while (written < total) {
        uint32_t n = total - written;
        if (n > 256) n = 256;
        for (uint32_t i = 0; i < n; ++i) {
            const int16_t v = kSine[phase >> 24];
            buf[2 * i] = v; buf[2 * i + 1] = v;
            phase += inc;
        }
        const uint32_t w = OutputWrite(buf, n);
        written += w;
        if (w < n) break;
        // Optional writer stall half-way: the ring runs dry, silence plays
        if (stall_ms && !stalled && written >= total / 2) {
            stalled = true;
            kos::process::SchedulerAPI::SleepThread(stall_ms);
        }
    }
    const bool drained = written == total && OutputDrain();
    const StreamStats st = OutputStats();
    const StopResult stop = OutputClose();
    OutputRelease();
    const uint32_t elapsed = NowMs() - t0;

    TextLine a;
    a.S("hdatone: ").U(freq).S(" Hz, ").U(ms).S(" ms at ").U(rate).S(" Hz: ").U((uint32_t)st.written_frames)
     .S(" frames written, ").U((uint32_t)st.played_frames).S(" played, ").U(elapsed).S(" ms");
    if (st.underruns)
        a.S(", ").U((uint32_t)st.skipped_frames).S(" silent frames from frame ").U((uint32_t)st.first_underrun);
    Say(sink, ctx, a);
    TextLine b;
    b.S("  ring ").U(kPeriods).S(" x ").U(kPeriodFrames).S(" frames, ").U(st.wraps).S(" wraps, ")
     .U(st.irqs).S(" irqs, ").U(st.underruns).S(" underruns, ").U(st.fifo_errors).S(" fifo errors, ")
     .U(st.desc_errors).S(" descriptor errors");
    Say(sink, ctx, b);
    TextLine c;
    c.S("  ").S(drained ? "drained" : "NOT drained").S(", ").S(StopResultName(stop))
     .S(g_stream.Quarantined() ? ", ring kept (engine still running)" : ", ring freed")
     .S(g_irq_ready ? "" : ", no IRQ (polled)");
    if (g_spurious) c.S(", ").U(g_spurious).S(" spurious irqs");
    c.S(", longest writer wait ").U(g_max_sleep_ms).S(" ms");
    Say(sink, ctx, c);
    return drained && stop != StopResult::NotStopped;
}

// ---------------------------------------------------------- boot self-test

namespace {

uint32_t g_test_args[3] = {440, 1000, 0};       // Hz, ms, writer stall

// "<hz>:<ms>[:<stall_ms>]" (or with commas): false when malformed
bool ParseTestArgs(const char* s, uint32_t out[3]) {
    for (int i = 0; i < 3; ++i) {
        if (*s < '0' || *s > '9') return i >= 2;
        uint32_t n = 0;
        while (*s >= '0' && *s <= '9') { if (n > 100000000u) return false; n = n * 10 + (uint32_t)(*s++ - '0'); }
        out[i] = n;
        if (*s == ':' || *s == ',') ++s;
        else if (*s == 0 || *s == '\n' || *s == ' ') return i >= 1;
        else return false;
    }
    return true;
}

void SelfTestThread() {
    kos::process::SchedulerAPI::SleepThread(1000);      // let the boot settle
    const uint32_t* a = g_test_args;
    TextLine l;
    l.S("audiotest: start ").U(a[0]).S(" Hz, ").U(a[1]).S(" ms, stall ").U(a[2]).S(" ms");
    Logger::Log(l.Str());
    const bool ok = HdaDriver::PlayTone(a[0], a[1], a[2],
        [](void*, const char* line) { Logger::Log(line); }, nullptr);
    Logger::Log(ok ? "audiotest: done ok" : "audiotest: done FAILED");
    for (;;) kos::process::SchedulerAPI::SleepThread(60000);
}

} // namespace

void HdaDriver::StartSelfTest() {
    char arg[64];
    if (kos::drivers::qemu::FwCfgRead("opt/kos/audiotest", arg, sizeof(arg)) < 0) return;
    uint32_t v[3] = {440, 1000, 0};
    if (!ParseTestArgs(arg, v) || v[0] < 20 || v[0] > 20000 || v[1] == 0 || v[1] > 60000 || v[2] > 10000) {
        Logger::Log("audiotest: bad opt/kos/audiotest (want <hz>:<ms>[:<stall_ms>])");
        Logger::Log("audiotest: done FAILED");
        return;
    }
    g_test_args[0] = v[0]; g_test_args[1] = v[1]; g_test_args[2] = v[2];
    const uint32_t tid = kos::process::ThreadManagerAPI::CreateSystemThread(
        (void*)SelfTestThread, kos::process::THREAD_SYSTEM_SERVICE, 16 * 1024,
        kos::process::PRIORITY_NORMAL, "audiotest");
    if (!tid) { Logger::Log("audiotest: no thread"); Logger::Log("audiotest: done FAILED"); }
}

}}}} // namespace
