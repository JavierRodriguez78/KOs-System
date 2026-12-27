// "gpucompute" (#273, #275, #276): see include/ui/gpu_compute.hpp and kernel/docs/gpu_compute.md.

#include <process/affinity.hpp>
#include <ui/gpu_compute.hpp>
#include <drivers/gpu/virgl_compute.hpp>
#include <drivers/gpu/virgl_model.hpp>
#include <drivers/gpu/model_gpu.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/heap.hpp>
#include <memory/pmm.hpp>
#include <process/scheduler.hpp>
#include <net/netstack.hpp>
#include <lib/serial.hpp>
#include <lib/stdio.hpp>
#include <lib/string.hpp>
#include <process/cpu_telemetry.hpp>

namespace kos { namespace ui {

namespace {

using namespace kos::drivers::gpu::virtio_gpu;

// scale: sqrt(6 / side), so that the values keep their size from layer to layer
struct Size { uint32_t side, layers; float scale; };
constexpr Size kSizes[] = {
    { 8, 2, 0.8660254f }, { 32, 2, 0.4330127f }, { 128, 2, 0.2165064f }, { 256, 2, 0.1530931f },
    { 512, 2, 0.1082532f }, { 1024, 2, 0.0765466f }, { 1024, 6, 0.0765466f },
};
constexpr uint32_t kRuns = 9;               // after the first; the median of them
constexpr uint32_t kCpuRuns = 3;
constexpr float kTolerance = 1e-4f;         // of the largest result. Set before measuring

volatile uint32_t g_taken = 0;
LayerProduct g_product;                     // too large for a thread's stack

struct Step { uint32_t side, layers; };
Gpu3dResult OpenStep(Gpu3d& g, void* a) { return g_product.Open(g, ((Step*)a)->side, ((Step*)a)->layers); }
Gpu3dResult StartStep(Gpu3d& g, void*) { return g_product.Start(g); }
Gpu3dResult WaitStep(Gpu3d& g, void*) { return g_product.Wait(g); }
Gpu3dResult ReadStep(Gpu3d& g, void*) { return g_product.Read(g); }
Gpu3dResult CloseStep(Gpu3d& g, void*) { g_product.Close(g); return Gpu3dResult::Ok; }
Gpu3dResult Do(Gpu3dResult (*fn)(Gpu3d&, void*), void* arg = nullptr) { return VirtioGpuDriver::With3d(fn, arg); }

uint32_t NowUs() { return (uint32_t)kos::net::stack::NowUs(); }

uint32_t Median(uint32_t* v, uint32_t n) {
    for (uint32_t i = 1; i < n; ++i)
        for (uint32_t k = i; k && v[k] < v[k - 1]; --k) { const uint32_t t = v[k]; v[k] = v[k - 1]; v[k - 1] = t; }
    return v[n / 2];
}

float Random(uint32_t& seed) {              // -1 to 1
    seed = seed * 1664525u + 1013904223u;
    return (float)(int32_t)(seed >> 8) * (1.0f / 8388608.0f) - 1.0f;
}

// Rows of weights held in memory, for LoadWeights
struct Held { const float* layer[LayerProduct::kMaxLayers]; uint32_t side; };
void FromMemory(void* ctx, uint32_t layer, uint32_t row, uint32_t rows, float* out) {
    const Held& h = *(const Held*)ctx;
    const float* w = h.layer[layer] + row * h.side;
    for (uint32_t i = 0; i < rows * h.side; ++i) out[i] = w[i];
}

// What the device may take now for a model, as the host counts it
uint32_t Allowance() { return WeightsAllowance(VirtioGpuDriver::Memory()); }

// Loads every layer of the open product, within `allowance` bytes in all
Gpu3dResult Load(const Size& z, LayerProduct::Source source, void* ctx, uint32_t allowance) {
    Gpu3dResult r = Gpu3dResult::Ok;
    for (uint32_t k = 0; k < z.layers && r == Gpu3dResult::Ok; ++k) {
        r = g_product.LoadWeights(VirtioGpuDriver::With3d, k, source, ctx, allowance);
        allowance -= r == Gpu3dResult::Ok ? z.side * z.side * 4 : 0;
    }
    return r;
}

// The largest difference, in 1e-9 of the largest result; kAllWrong when there
// is nothing to compare
constexpr uint32_t kAllWrong = 1000000000;
uint32_t ErrorE9(const float* got, const float* want, uint32_t n) {
    float most = 0, off = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const float d = got[i] > want[i] ? got[i] - want[i] : want[i] - got[i];
        if (!(got[i] - got[i] == 0)) return kAllWrong;      // NaN or infinite
        if (want[i] > most) most = want[i];
        if (d > off) off = d;
    }
    return !(most > 0) || off > most ? kAllWrong : (uint32_t)(off / most * 1e9f);
}
constexpr uint32_t kToleranceE9 = (uint32_t)(kTolerance * 1e9f);

struct Times { uint32_t upload, first, send, wait, read, total, cpu, error_e9; bool right; };

Gpu3dResult Measure(const Size& z, float* const* weights, float* work, Times* t) {
    uint32_t seed = z.side * 31 + z.layers;
    Held held = {};
    held.side = z.side;
    for (uint32_t k = 0; k < z.layers; ++k) {
        float* w = weights[k];
        for (uint32_t i = 0; i < z.side * z.side; ++i) w[i] = Random(seed) * z.scale;
        held.layer[k] = w;
    }
    for (uint32_t i = 0; i < z.side; ++i) g_product.Input()[i] = (Random(seed) + 1) * 0.5f;

    const uint32_t allowance = Allowance();
    uint32_t at = NowUs();
    Gpu3dResult r = Load(z, FromMemory, &held, allowance);
    if (r != Gpu3dResult::Ok) return r;
    t->upload = NowUs() - at;

    // As it would be used: send, and wait for the result
    uint32_t v[3][kRuns];
    for (uint32_t i = 0; i <= kRuns; ++i) {
        at = NowUs();
        r = Do(StartStep);
        if (r == Gpu3dResult::Ok) r = Do(ReadStep);
        if (r != Gpu3dResult::Ok) return r;
        if (i == 0) t->first = NowUs() - at;        // with the shaders' compilation
        else v[0][i - 1] = NowUs() - at;
    }
    t->total = Median(v[0], kRuns);
    // And where the time goes, with a wait of its own before the read
    for (uint32_t i = 0; i < kRuns; ++i) {
        at = NowUs();
        r = Do(StartStep);
        const uint32_t sent = NowUs();
        if (r == Gpu3dResult::Ok) r = Do(WaitStep);
        const uint32_t done = NowUs();
        if (r == Gpu3dResult::Ok) r = Do(ReadStep);
        if (r != Gpu3dResult::Ok) return r;
        v[0][i] = sent - at;
        v[1][i] = done - sent;
        v[2][i] = NowUs() - done;
    }
    t->send = Median(v[0], kRuns);
    t->wait = Median(v[1], kRuns);
    t->read = Median(v[2], kRuns);

    const float* want = nullptr;
    for (uint32_t i = 0; i < kCpuRuns; ++i) {
        at = NowUs();
        want = LayerProductCpu(held.layer, z.side, z.layers, g_product.Input(), work);
        v[0][i] = NowUs() - at;
    }
    t->cpu = Median(v[0], kCpuRuns);

    t->error_e9 = ErrorE9(g_product.Output(), want, z.side);
    t->right = t->error_e9 <= kToleranceE9;
    return Gpu3dResult::Ok;
}

// ---- "gpucompute memory" (#275): the weights are on the device only

constexpr Size kBig[] = { { 1024, 6, 0.0765466f }, { 2048, 6, 0.0541266f } };     // 24 and 96 MiB
constexpr uint32_t kInferences = 300;       // with two inputs in turns
constexpr uint32_t kReloads = 20;
constexpr uint32_t kSmallCard = 16u << 20;  // a card with less room than the model

// Weights made as they are asked for: nobody holds the model in RAM
struct Made { uint32_t side; float scale; uint32_t peak; };
void FromSeed(void* ctx, uint32_t layer, uint32_t row, uint32_t rows, float* out) {
    Made& m = *(Made*)ctx;
    const uint32_t used = kos::memory::Heap::Used();
    if (used > m.peak) m.peak = used;
    for (uint32_t y = row; y < row + rows; ++y) {
        uint32_t seed = (layer * m.side + y + 1) * 2654435761u;
        for (uint32_t i = 0; i < m.side; ++i) *out++ = Random(seed) * m.scale;
    }
}

void MakeInput(uint32_t side, uint32_t which, float* in) {
    uint32_t seed = side * 31 + which * 977;
    for (uint32_t i = 0; i < side; ++i) in[i] = (Random(seed) + 1) * 0.5f;
}

// The card's free KiB now: older answers are kept for a while, and the host
// may take a moment to give memory back
uint32_t CardFreeKib() {
    kos::process::SchedulerAPI::SleepThread(VirtioGpuDriver::kMemoryMaxAgeUs / 1000 + 500);
    return VirtioGpuDriver::Memory().free_kib;
}

struct Usage { uint32_t heap, frames, card; Gpu3d::Stats gpu; };
Usage Now() {
    Usage u;
    u.card = CardFreeKib();
    u.heap = kos::memory::Heap::Used();
    u.frames = kos::memory::PMM::FreeFrames();
    u.gpu = VirtioGpuDriver::ResourceStats();
    return u;
}
bool SameDevice(const Usage& a, const Usage& b) {
    return a.gpu.resources == b.gpu.resources && a.gpu.bytes == b.gpu.bytes && a.gpu.device_bytes == b.gpu.device_bytes;
}
// Signed, for %d
int32_t Kib(uint32_t to, uint32_t from) { return (int32_t)(to - from) / 1024; }

// `work`: 3 sides for LayerProductCpu, 2 for what the CPU says of each
// input, and 1 for an input
template <class Say> void MemoryRun(char* line, uint32_t size, const Say& say, float* work) {
    uint32_t right = 0, tried = 0;
    const auto verdict = [&](bool ok) { ++tried; right += ok; return ok ? "ok" : "WRONG"; };
    for (const Size& z : kBig) {
        Made made = { z.side, z.scale, 0 };
        float* want[2] = { work + 3 * z.side, work + 4 * z.side };
        float* in = work + 5 * z.side;
        for (uint32_t i = 0; i < 2; ++i) {
            MakeInput(z.side, i, in);
            const float* y = LayerProductCpu(FromSeed, &made, z.side, z.layers, in, work);
            for (uint32_t k = 0; k < z.side; ++k) want[i][k] = y[k];
        }
        const uint32_t model = z.side * z.side * 4 * z.layers;
        Step s = { z.side, z.layers };

        // Loaded, used many times, read back
        const Usage before = Now();
        made.peak = 0;
        uint32_t at = NowUs(), worst = 0, done = 0;
        Gpu3dResult r = Do(OpenStep, &s);
        if (r == Gpu3dResult::Ok) r = Load(z, FromSeed, &made, Allowance());
        const uint32_t load_us = NowUs() - at;
        const Usage loaded = Now();
        for (; done < kInferences && r == Gpu3dResult::Ok; ++done) {
            MakeInput(z.side, done % 2, g_product.Input());
            r = Do(StartStep);
            if (r == Gpu3dResult::Ok) r = Do(ReadStep);
            const uint32_t e = r == Gpu3dResult::Ok ? ErrorE9(g_product.Output(), want[done % 2], z.side) : kAllWrong;
            if (e > worst) worst = e;
        }
        uint32_t intact = 0;
        for (uint32_t k = 0; k < z.layers && r == Gpu3dResult::Ok; ++k) {
            r = g_product.CheckWeights(VirtioGpuDriver::With3d, k);
            intact += r == Gpu3dResult::Ok;
        }
        Do(CloseStep);
        const Usage after = Now();
        kos::sys::snprintf(line, size,
            "gpucompute: memory side=%u model_kib=%u load_us=%u ram_loaded_kib=%d ram_peak_kib=%d ram_after_kib=%d "
            "ram_frames_kib=%d device_kib=%d card_loaded_kib=%d card_after_kib=%d inferences=%u error_e9=%u layers_intact=%u result=\"%s\" %s",
            z.side, model / 1024, load_us, Kib(loaded.heap, before.heap), Kib(made.peak, before.heap), Kib(after.heap, before.heap),
            (int32_t)(before.frames - after.frames) * 4, Kib(loaded.gpu.device_bytes, before.gpu.device_bytes),
            before.card == kMemoryUnknown ? 0 : (int32_t)(before.card - loaded.card),
            before.card == kMemoryUnknown ? 0 : (int32_t)(before.card - after.card), done, worst, intact, Gpu3dResultName(r),
            verdict(r == Gpu3dResult::Ok && done == kInferences && worst <= kToleranceE9 && intact == z.layers && SameDevice(before, after)));
        say();
        if (model != kBig[0].side * kBig[0].side * 4 * kBig[0].layers) continue;

        // Not enough room: refused midway, all of it freed, and the CPU answers
        r = Do(OpenStep, &s);
        if (r == Gpu3dResult::Ok) r = Load(z, FromSeed, &made, kSmallCard);
        const uint32_t had = VirtioGpuDriver::ResourceStats().device_bytes;
        Do(CloseStep);
        const Usage refused = Now();
        MakeInput(z.side, 0, in);
        const uint32_t cpu = r == Gpu3dResult::Ok ? kAllWrong
            : ErrorE9(LayerProductCpu(FromSeed, &made, z.side, z.layers, in, work), want[0], z.side);
        kos::sys::snprintf(line, size, "gpucompute: refusal room_kib=%u taken_kib=%d left_kib=%d result=\"%s\" cpu_error_e9=%u %s",
            kSmallCard / 1024, Kib(had, before.gpu.device_bytes), Kib(refused.gpu.device_bytes, before.gpu.device_bytes),
            Gpu3dResultName(r), cpu, verdict(r == Gpu3dResult::NoMemory && SameDevice(before, refused) && cpu == 0));
        say();

        // Again and again: nothing is lost on either side
        const Usage start = Now();
        uint32_t times = 0;
        for (r = Gpu3dResult::Ok; times < kReloads && r == Gpu3dResult::Ok; times += r == Gpu3dResult::Ok) {
            r = Do(OpenStep, &s);
            if (r == Gpu3dResult::Ok) r = Load(z, FromSeed, &made, Allowance());
            Do(CloseStep);
        }
        const Usage end = Now();
        kos::sys::snprintf(line, size, "gpucompute: reload times=%u ram_kib=%d ram_frames_kib=%d card_kib=%d result=\"%s\" %s",
            times, Kib(end.heap, start.heap), (int32_t)(start.frames - end.frames) * 4,
            start.card == kMemoryUnknown ? 0 : (int32_t)(start.card - end.card), Gpu3dResultName(r),
            verdict(times == kReloads && SameDevice(start, end)));
        say();
    }
    kos::sys::snprintf(line, size, "gpucompute: memory done right=%u of=%u", right, tried);
    say();
}

// ---- "gpucompute posted" (#276): the work is sent, and nobody waits for it

constexpr uint32_t kPosted = 50, kGivenUp = 10;
constexpr uint32_t kLimitUs = 2000000;      // an inference's deadline

// Interrupts are off in these two: the longest they took
uint32_t g_step_us = 0;
constexpr uint32_t kLockUs = 5000;          // it waits this long for the 3D lock, then rests
// All the time an inference was not looked at (asleep, and then waiting for a
// CPU), and all it waited for the 3D lock
uint32_t g_away_us = 0, g_lock_us = 0, g_in_us = 0, g_rests = 0, g_rest_max_us = 0;
struct Clock { uint32_t limit; };
template <class F> Gpu3dResult Timed(const F& f) {
    const uint32_t at = NowUs();
    const Gpu3dResult r = f(at);
    const uint32_t us = NowUs() - at;
    if (us > g_step_us) g_step_us = us;
    g_in_us = us;
    return r;
}
Gpu3dResult BeginStep(Gpu3d& g, void* a) { return Timed([&](uint32_t now) { return g_product.Begin(g, now, ((Clock*)a)->limit); }); }
Gpu3dResult NextStep(Gpu3d& g, void*) { return Timed([&](uint32_t now) { return g_product.Step(g, now); }); }
void Rest() {
    const uint32_t at = NowUs();
    kos::process::SchedulerAPI::SleepThread(1);
    const uint32_t us = NowUs() - at;
    g_away_us += us;
    ++g_rests;
    if (us > g_rest_max_us) g_rest_max_us = us;
}
Gpu3dResult DoTimed(Gpu3dResult (*fn)(Gpu3d&, void*), void* arg = nullptr) {
    const uint32_t at = NowUs();
    Gpu3dResult r = Gpu3dResult::Busy;
    g_in_us = 0;
    VirtioGpuDriver::TryWith3d(fn, arg, kLockUs, &r);
    g_lock_us += NowUs() - at - g_in_us;
    return r;
}

// Sends one when the device has returned what it had, and lets others run
// until it ends
Gpu3dResult Inference(uint32_t limit) {
    Clock c = { limit };
    Gpu3dResult r;
    const uint32_t at = NowUs();
    while ((r = DoTimed(BeginStep, &c)) == Gpu3dResult::Busy && NowUs() - at < kLimitUs) Rest();
    if (r != Gpu3dResult::Ok) return r;
    // Busy: the lock was not free. Then nobody looked at the deadline
    while ((r = DoTimed(NextStep)) == Gpu3dResult::Pending || r == Gpu3dResult::Busy) {
        if (r == Gpu3dResult::Busy && NowUs() - at > 2 * kLimitUs) { g_product.Cancel(); return Gpu3dResult::Late; }
        Rest();
    }
    return r;
}

// What the device says when it is waited for (right: see "gpucompute memory")
Gpu3dResult Waited(uint32_t side, uint32_t which, float* out) {
    MakeInput(side, which, g_product.Input());
    Gpu3dResult r = Do(StartStep);
    if (r == Gpu3dResult::Ok) r = Do(ReadStep);
    for (uint32_t i = 0; i < side; ++i) out[i] = g_product.Output()[i];
    return r;
}

template <class Say> void PostedRun(char* line, uint32_t size, const Say& say, float* work) {
    uint32_t right = 0;
    for (const Size& z : kBig) {
        Made made = { z.side, z.scale, 0 };
        Step s = { z.side, z.layers };
        float* want[2] = { work, work + z.side };
        Gpu3dResult r = Do(OpenStep, &s);
        if (r == Gpu3dResult::Ok) r = Load(z, FromSeed, &made, Allowance());
        for (uint32_t i = 0; i < 2 && r == Gpu3dResult::Ok; ++i) r = Waited(z.side, i, want[i]);
        VirtioGpuDriver::LongestLockUs(true);
        uint32_t times[kPosted], done = 0, worst = 0, late = 0, cancelled = 0;
        g_step_us = 0;
        const auto check = [&](uint32_t which) {
            const uint32_t e = r == Gpu3dResult::Ok ? ErrorE9(g_product.Output(), want[which], z.side) : kAllWrong;
            if (e > worst) worst = e;
        };
        for (; done < kPosted && r == Gpu3dResult::Ok; ++done) {
            MakeInput(z.side, done % 2, g_product.Input());
            const uint32_t at = NowUs();
            r = Inference(kLimitUs);
            times[done] = NowUs() - at;
            check(done % 2);
        }
        // Given up, then another input: the old result must not appear
        for (uint32_t i = 0; i < kGivenUp && r == Gpu3dResult::Ok; ++i) {
            MakeInput(z.side, 0, g_product.Input());
            late += Inference(1) == Gpu3dResult::Late;
            Clock c = { kLimitUs };
            while ((r = Do(BeginStep, &c)) == Gpu3dResult::Busy) Rest();
            Do([](Gpu3d&, void*) { g_product.Cancel(); return Gpu3dResult::Ok; });
            cancelled += Do(NextStep) == Gpu3dResult::BadArgs;
            while ((r = Do(BeginStep, &c)) == Gpu3dResult::Busy) Rest();
            Do([](Gpu3d&, void*) { g_product.Cancel(); return Gpu3dResult::Ok; });
            // Its input is the device's until it returns it
            while (Do([](Gpu3d& g, void*) { return g_product.Settled(g); }) == Gpu3dResult::Pending) Rest();
            MakeInput(z.side, 1, g_product.Input());
            r = Inference(kLimitUs);
            check(1);
        }
        const uint32_t step = g_step_us;
        // To compare: the same, waiting with the lock
        VirtioGpuDriver::LongestLockUs(true);
        uint32_t whole = 0;
        for (uint32_t i = 0; i < 10 && r == Gpu3dResult::Ok; ++i) {
            r = Waited(z.side, 0, work + 2 * z.side);
            const uint32_t us = VirtioGpuDriver::LongestLockUs(false);
            if (us > whole) whole = us;
        }
        Do(CloseStep);
        const bool ok = r == Gpu3dResult::Ok && done == kPosted && worst <= kToleranceE9 && late == kGivenUp && cancelled == kGivenUp;
        right += ok;
        kos::sys::snprintf(line, size, "gpucompute: posted side=%u model_kib=%u inferences=%u median_us=%u step_max_us=%u waiting_max_us=%u "
                           "late=%u cancelled=%u error_e9=%u result=\"%s\" %s", z.side, z.side * z.side * 4 * z.layers / 1024, done,
                           done ? Median(times, done) : 0, step, whole, late, cancelled, worst, Gpu3dResultName(r), ok ? "ok" : "WRONG");
        say();
    }
    kos::sys::snprintf(line, size, "gpucompute: posted done right=%u of=2", right);
    say();
}

// ---- "gpucompute latency 0|1": inferences in alternate blocks, for
// tools/gpu_async_latency.py, which reads what the desktop and the program in
// front do meanwhile. They start when that program draws

constexpr uint32_t kBlocks = 8, kBlockUs = 10000000, kEveryUs = 250000;
const char* const kOrders[2] = { "01101001", "10010110" };      // 1: with inferences
uint32_t g_order = 0;

void LatencyThread() {
    char line[256];
    const auto say = [&] { kos::lib::serial_write(line); kos::lib::serial_write("\n"); };
    const Size& z = kBig[1];
    Made made = { z.side, z.scale, 0 };
    Step s = { z.side, z.layers };
    float* want = (float*)kos::memory::Heap::Alloc(z.side * 4, 16);
    Gpu3dResult r = want ? Do(OpenStep, &s) : Gpu3dResult::NoMemory;
    if (r == Gpu3dResult::Ok) r = Load(z, FromSeed, &made, Allowance());
    if (r == Gpu3dResult::Ok) r = Waited(z.side, 0, want);
    kos::sys::snprintf(line, sizeof line, "gpucompute: latency loaded result=\"%s\"", Gpu3dResultName(r));
    say();
    namespace tm = kos::process::telemetry;
    uint32_t drawing = 0;
    for (uint32_t i = 0; i < 120 && drawing < 3 && r == Gpu3dResult::Ok; ++i) {
        kos::process::SchedulerAPI::SleepThread(1000);
        tm::Sample sample;
        drawing = tm::Copy(&sample, 1) && sample.frames ? drawing + 1 : 0;
    }
    if (r == Gpu3dResult::Ok && drawing < 3) r = Gpu3dResult::Late;
    for (uint32_t b = 0; b < kBlocks && r == Gpu3dResult::Ok; ++b) {
        const bool on = kOrders[g_order][b] == '1';
        uint32_t times[64], done = 0, wrong = 0, away = 0, locked = 0, rests = 0;
        g_rest_max_us = 0;
        g_step_us = 0;
        VirtioGpuDriver::LongestLockUs(true);
        kos::sys::snprintf(line, sizeof line, "gpucompute: block=%u on=%u begins", b, (uint32_t)on);
        say();
        const uint32_t began = NowUs();
        while (NowUs() - began < kBlockUs && r == Gpu3dResult::Ok) {
            if (!on) { kos::process::SchedulerAPI::SleepThread(50); continue; }
            const uint32_t at = NowUs();
            MakeInput(z.side, 0, g_product.Input());
            g_away_us = g_lock_us = g_rests = 0;
            r = Inference(kLimitUs);
            away += g_away_us;
            locked += g_lock_us;
            rests += g_rests;
            wrong += r != Gpu3dResult::Ok || ErrorE9(g_product.Output(), want, z.side) > kToleranceE9;
            if (done < 64) times[done++] = NowUs() - at;
            while (NowUs() - at < kEveryUs) Rest();
        }
        kos::sys::snprintf(line, sizeof line, "gpucompute: block=%u on=%u ends inferences=%u wrong=%u median_us=%u away_us=%u rests=%u rest_max_us=%u lock_wait_us=%u step_max_us=%u lock_max_us=%u",
                           b, (uint32_t)on, done, wrong, done ? Median(times, done) : 0, done ? away / done : 0, done ? rests / done : 0, g_rest_max_us, done ? locked / done : 0,
                           g_step_us, VirtioGpuDriver::LongestLockUs(false));
        say();
    }
    Do(CloseStep);
    kos::memory::Heap::Free(want);
    kos::sys::snprintf(line, sizeof line, "gpucompute: latency done result=\"%s\"", Gpu3dResultName(r));
    say();
    __atomic_store_n(&g_taken, 0u, __ATOMIC_RELEASE);
}


// --- Model files on the device (#277) ---

namespace cm = kos::process::cpumodel;
struct ModelSize { uint32_t widths[6]; uint32_t count; };
constexpr ModelSize kModels[] = {
    { { 6, 8, 5 }, 3 },                         // today's shape: 101 parameters
    { { 6, 64, 64, 5 }, 4 },
    { { 6, 256, 256, 5 }, 4 },
    { { 6, 512, 512, 512, 5 }, 5 },
    { { 6, 1000, 1000, 5 }, 4 },                // about a million, the format's most
};
constexpr uint32_t kModelInferences = 20, kModelPosted = 5;
ModelProduct g_model;

struct ModelStep { const cm::Net* net; uint32_t limit; };
Gpu3dResult ModelOpenStep(Gpu3d& g, void* a) { return g_model.Open(g, *((ModelStep*)a)->net); }
Gpu3dResult ModelStartStep(Gpu3d& g, void*) { return g_model.Start(g); }
Gpu3dResult ModelReadStep(Gpu3d& g, void*) { return g_model.Read(g); }
Gpu3dResult ModelBeginStep(Gpu3d& g, void* a) { return g_model.Begin(g, NowUs(), ((ModelStep*)a)->limit); }
Gpu3dResult ModelNextStep(Gpu3d& g, void*) { return g_model.Step(g, NowUs()); }
Gpu3dResult ModelCloseStep(Gpu3d& g, void*) { g_model.Close(g); return Gpu3dResult::Ok; }

// One inference without waiting, as a service would: TryWith3d and rests
Gpu3dResult ModelPosted(ModelStep* s) {
    Gpu3dResult r;
    const uint32_t at = NowUs();
    while ((r = DoTimed(ModelBeginStep, s)) == Gpu3dResult::Busy && NowUs() - at < kLimitUs) Rest();
    if (r != Gpu3dResult::Ok) return r;
    while ((r = DoTimed(ModelNextStep)) == Gpu3dResult::Pending || r == Gpu3dResult::Busy) {
        if (r == Gpu3dResult::Busy && NowUs() - at > 2 * kLimitUs) { g_model.Product().Cancel(); return Gpu3dResult::Late; }
        Rest();
    }
    return r;
}

void Widths(const ModelSize& z, char* out, uint32_t size) {
    out[0] = 0;
    for (uint32_t i = 0, n = 0; i < z.count && n + 6 < size; ++i)
        n += (uint32_t)kos::sys::snprintf(out + n, size - n, i ? "-%u" : "%u", z.widths[i]);
}

template <class Say> void ModelRun(char* line, uint32_t size, const Say& say) {
    const kos::drivers::gpu::modelgpu::State st = kos::drivers::gpu::modelgpu::GetState();
    kos::sys::snprintf(line, size, "gpucompute: model boot_check=\"%s\"", kos::drivers::gpu::modelgpu::StateName(st));
    say();
    uint32_t right = 0, tried = 0;
    for (const ModelSize& z : kModels) {
        ++tried;
        char shape[48];
        Widths(z, shape, sizeof shape);
        cm::Net net;
        uint32_t params = 0;
        for (uint32_t l = 1; l < z.count; ++l) params += z.widths[l - 1] * z.widths[l] + z.widths[l];
        const uint32_t floats = 2 * cm::kInputs + params;
        float* storage = (float*)kos::memory::Heap::Alloc(floats * 4, 16);
        float* scratch = (float*)kos::memory::Heap::Alloc(2 * 1024 * 4, 16);
        Gpu3dResult r = storage && scratch && MakeTestNet(z.widths, z.count, tried, storage, floats, net) ? Gpu3dResult::Ok : Gpu3dResult::NoMemory;
        ModelStep s = { &net, kLimitUs };
        uint32_t load_us = 0, gpu[kModelInferences], cpu[kModelInferences], done = 0, agree = 0, same = 0, proposed = 0;
        uint32_t worst = 0, traffic_wrong = 0, posted = 0, first_us = 0;
        if (r == Gpu3dResult::Ok) {
            const uint32_t at = NowUs();
            r = Do(ModelOpenStep, &s);
            if (r == Gpu3dResult::Ok) r = g_model.Load(VirtioGpuDriver::With3d, Allowance());
            load_us = NowUs() - at;
        }
        const uint32_t device_kib = g_model.DeviceBytes() / 1024;
        for (uint32_t i = 0; i <= kModelInferences && r == Gpu3dResult::Ok; ++i) {
            float f[cm::kInputs];
            MakeTestFeatures(tried * 1000 + i, f);
            const LayerProduct::Traffic before = g_model.Product().GetTraffic();
            uint32_t at = NowUs();
            if (!g_model.SetInput(f)) { r = Gpu3dResult::BadArgs; break; }
            r = Do(ModelStartStep);
            if (r == Gpu3dResult::Ok) r = Do(ModelReadStep);
            const cm::Decision dg = g_model.Decide();
            const uint32_t gpu_us = NowUs() - at;
            if (r != Gpu3dResult::Ok) break;
            const LayerProduct::Traffic& after = g_model.Product().GetTraffic();
            traffic_wrong += after.uploads - before.uploads != 1 || after.downloads - before.downloads != 1 ||
                             after.download_bytes - before.download_bytes != ModelWidth(cm::kOutputs) * 4;
            at = NowUs();
            const cm::Decision dc = cm::InferNet(net, f, scratch, 2 * 1024);
            const uint32_t cpu_us = NowUs() - at;
            if (i == 0) { first_us = gpu_us; continue; }      // with the shaders' compilation
            const ScoreCompare c = CompareScores(dg, dc);
            if (c.error_e9 > worst) worst = c.error_e9;
            agree += c.agree;
            same += dg.proposed && dc.proposed && dg.action == dc.action;
            proposed += dc.proposed;
            gpu[done] = gpu_us;
            cpu[done++] = cpu_us;
        }
        for (uint32_t i = 0; i < kModelPosted && r == Gpu3dResult::Ok; ++i) {
            float f[cm::kInputs];
            MakeTestFeatures(tried * 2000 + i, f);
            if (!g_model.SetInput(f)) { r = Gpu3dResult::BadArgs; break; }
            r = ModelPosted(&s);
            if (r == Gpu3dResult::Ok) posted += CompareScores(g_model.Decide(), cm::InferNet(net, f, scratch, 2 * 1024)).agree;
        }
        Do(ModelCloseStep);
        kos::memory::Heap::Free(storage);
        kos::memory::Heap::Free(scratch);
        const bool ok = r == Gpu3dResult::Ok && done == kModelInferences && agree == done && proposed == done &&
                        traffic_wrong == 0 && posted == kModelPosted;
        right += ok;
        kos::sys::snprintf(line, size,
            "gpucompute: model widths=%s params=%u device_kib=%u load_us=%u first_us=%u gpu_us=%u cpu_us=%u "
            "inferences=%u agree=%u same_action=%u error_e9=%u traffic_wrong=%u posted=%u result=\"%s\" %s",
            shape, params, device_kib, load_us, first_us, done ? Median(gpu, done) : 0, done ? Median(cpu, done) : 0,
            done, agree, same, worst, traffic_wrong, posted, Gpu3dResultName(r), ok ? "ok" : "WRONG");
        say();
    }
    // Not finite: the inputs are refused before anything is sent, the
    // scores give no proposal; the same on the CPU
    {
        ++tried;
        const ModelSize& z = kModels[1];
        uint32_t params = 0;
        for (uint32_t l = 1; l < z.count; ++l) params += z.widths[l - 1] * z.widths[l] + z.widths[l];
        const uint32_t floats = 2 * cm::kInputs + params;
        float* storage = (float*)kos::memory::Heap::Alloc(floats * 4, 16);
        float* scratch = (float*)kos::memory::Heap::Alloc(2 * 1024 * 4, 16);
        cm::Net net;
        Gpu3dResult r = storage && scratch && MakeTestNet(z.widths, z.count, 9, storage, floats, net) ? Gpu3dResult::Ok : Gpu3dResult::NoMemory;
        ModelStep s = { &net, kLimitUs };
        float f[cm::kInputs];
        MakeTestFeatures(5, f);
        f[1] = __builtin_nanf("");
        bool input_ok = false, output_ok = false;
        if (r == Gpu3dResult::Ok) {
            r = Do(ModelOpenStep, &s);
            if (r == Gpu3dResult::Ok) r = g_model.Load(VirtioGpuDriver::With3d, Allowance());
            const uint32_t sent = g_model.Product().GetTraffic().uploads;
            input_ok = r == Gpu3dResult::Ok && !g_model.SetInput(f) && Do(ModelStartStep) == Gpu3dResult::BadArgs &&
                       g_model.Product().GetTraffic().uploads == sent && g_model.Decide().status == cm::Status::NotFiniteInput &&
                       cm::InferNet(net, f, scratch, 2 * 1024).status == cm::Status::NotFiniteInput;
            Do(ModelCloseStep);
        }
        if (r == Gpu3dResult::Ok) {
            for (uint32_t i = 2 * cm::kInputs; i < floats; ++i) storage[i] = 3e30f;
            MakeTestFeatures(5, f);
            r = Do(ModelOpenStep, &s);
            if (r == Gpu3dResult::Ok) r = g_model.Load(VirtioGpuDriver::With3d, Allowance());
            if (r == Gpu3dResult::Ok && g_model.SetInput(f)) r = Do(ModelStartStep);
            if (r == Gpu3dResult::Ok) r = Do(ModelReadStep);
            const cm::Decision dg = g_model.Decide();
            output_ok = r == Gpu3dResult::Ok && !dg.proposed && dg.status == cm::Status::NotFiniteOutput &&
                        cm::InferNet(net, f, scratch, 2 * 1024).status == cm::Status::NotFiniteOutput;
            Do(ModelCloseStep);
        }
        kos::memory::Heap::Free(storage);
        kos::memory::Heap::Free(scratch);
        right += input_ok && output_ok;
        kos::sys::snprintf(line, size, "gpucompute: model not_finite input=%s scores=%s result=\"%s\" %s",
                           input_ok ? "refused" : "WRONG", output_ok ? "no-proposal" : "WRONG", Gpu3dResultName(r),
                           input_ok && output_ok ? "ok" : "WRONG");
        say();
    }
    kos::sys::snprintf(line, size, "gpucompute: model done right=%u of=%u", right, tried);
    say();
}

bool Is(const char* a, const char* b) { return kos::lib::String::strcmp((const int8_t*)a, (const int8_t*)b) == 0; }

} // namespace

bool RunGpuCompute(const char* mode, void (*sink)(void* ctx, const char* line), void* ctx) {
    const bool memory = Is(mode, "memory"), posted = Is(mode, "posted"), second = Is(mode, "latency 1");
    const bool latency = second || Is(mode, "latency 0"), model = Is(mode, "model");
    if (*mode && !memory && !posted && !latency && !model) return false;
    char line[512];
    const auto say = [&] {
        sink(ctx, line);
        kos::lib::serial_write(line);
        kos::lib::serial_write("\n");
    };
    if (__atomic_exchange_n(&g_taken, 1u, __ATOMIC_ACQUIRE)) { sink(ctx, "gpucompute: already running"); return true; }
    const VirglCaps& caps = VirtioGpuDriver::GetVirgl().caps;
    const bool ready = VirtioGpuDriver::Ready3d();
    kos::sys::snprintf(line, sizeof line, "gpucompute: host=\"%s\" float_textures=%u compute_shaders=%u",
                       ready && caps.renderer[0] ? caps.renderer : "-", (uint32_t)(ready && caps.float_textures),
                       (uint32_t)(ready && (caps.bits & CAP_COMPUTE_SHADER) != 0));
    say();
    uint32_t right = 0, tried = 0;
    float* work = nullptr;
    if (!ready) kos::sys::snprintf(line, sizeof line, "gpucompute: no 3D device: the CPU computes");
    else if (!caps.float_textures) kos::sys::snprintf(line, sizeof line, "gpucompute: no float textures on this host: the CPU computes");
    else if (!(work = (float*)kos::memory::Heap::Alloc(6 * LayerProduct::kMaxSide * sizeof(float), 16)))
        kos::sys::snprintf(line, sizeof line, "gpucompute: no memory");
    if (work && latency) {
        kos::memory::Heap::Free(work);
        g_order = second;
        // It hardly runs, but must run soon after it wakes: CPU 0 is the
        // desktop's, and a program that draws can keep the other for 100 ms
        auto* t = kos::process::g_scheduler->CreateTask((void*)&LatencyThread, 16384, kos::process::PRIORITY_HIGH, "gpucompute",
                                                        nullptr, kos::process::affinity::kAny);
        if (t) { sink(ctx, "gpucompute: latency: start a program that draws"); return true; }
        work = nullptr;
        kos::sys::snprintf(line, sizeof line, "gpucompute: no thread");
    }
    if (!work) {
        say();
    } else {
        if (memory) MemoryRun(line, sizeof line, say, work);
        else if (model) ModelRun(line, sizeof line, say);
        else if (posted) PostedRun(line, sizeof line, say, work);
        else for (const Size& z : kSizes) {
            ++tried;
            Times t = {};
            Step s = { z.side, z.layers };
            float* weights[LayerProduct::kMaxLayers] = {};      // for the CPU's turn
            bool held = true;
            for (uint32_t k = 0; k < z.layers && held; ++k)
                held = (weights[k] = (float*)kos::memory::Heap::Alloc(z.side * z.side * (uint32_t)sizeof(float), 16)) != nullptr;
            Gpu3dResult r = held ? Do(OpenStep, &s) : Gpu3dResult::NoMemory;
            if (r == Gpu3dResult::Ok) {
                r = Measure(z, weights, work, &t);
                Do(CloseStep);
            }
            for (float* w : weights) kos::memory::Heap::Free(w);
            if (r != Gpu3dResult::Ok) {
                kos::sys::snprintf(line, sizeof line, "gpucompute: side=%u layers=%u failed: %s", z.side, z.layers, Gpu3dResultName(r));
            } else {
                right += t.right;
                kos::sys::snprintf(line, sizeof line,
                    "gpucompute: side=%u layers=%u params=%u upload_us=%u first_us=%u gpu_us=%u send_us=%u wait_us=%u "
                    "read_us=%u cpu_us=%u error_e9=%u %s",
                    z.side, z.layers, z.side * z.side * z.layers, t.upload, t.first, t.total, t.send, t.wait, t.read, t.cpu,
                    t.error_e9, t.right ? "ok" : "WRONG");
            }
            say();
        }
        kos::memory::Heap::Free(work);
    }
    const Gpu3d::Stats g = VirtioGpuDriver::ResourceStats();
    kos::sys::snprintf(line, sizeof line, "gpucompute: done right=%u of=%u resources_left=%u", right, tried, g.resources);
    say();
    __atomic_store_n(&g_taken, 0u, __ATOMIC_RELEASE);
    return true;
}


// Protected benchmark worker: the parent takes an authenticated one-shot
// mailbox. The child supplies only a bounded scalar recipe. GPU resources
// belong to this operation's local context, not the legacy global product or
// the learning service. No driver call takes place in a syscall.
namespace {
struct ProtectedMatrix {
    LayerProduct product;
    const kos_gpu_compute_request_t& req;
    static Gpu3dResult Open(Gpu3d& g,void* a) {
        auto& m=*static_cast<ProtectedMatrix*>(a);
        return m.product.Open(g,m.req.side,m.req.layers);
    }
    static Gpu3dResult Close(Gpu3d& g,void* a) {
        static_cast<ProtectedMatrix*>(a)->product.Close(g);return Gpu3dResult::Ok;
    }
    static void Rows(void* a,uint32_t layer,uint32_t row,uint32_t rows,float* out) {
        const auto& r=static_cast<ProtectedMatrix*>(a)->req;
        for(uint32_t y=0;y<rows;++y)for(uint32_t x=0;x<r.side;++x)
            *out++=kos_gpu_compute_weight(r.seed,layer,row+y,x,r.side);
    }
};
struct ProtectedModel {
    ModelProduct product;
    cm::Net net;
    static Gpu3dResult Open(Gpu3d& g,void* a) {
        auto& m=*static_cast<ProtectedModel*>(a);return m.product.Open(g,m.net);
    }
    static Gpu3dResult Close(Gpu3d& g,void* a) {
        static_cast<ProtectedModel*>(a)->product.Close(g);return Gpu3dResult::Ok;
    }
};
struct ProtectedStep {
    LayerProduct* product;
    uint32_t now,limit;
    static Gpu3dResult Begin(Gpu3d& g,void* a) {
        auto& s=*static_cast<ProtectedStep*>(a);return s.product->Begin(g,s.now,s.limit);
    }
    static Gpu3dResult Next(Gpu3d& g,void* a) {
        auto& s=*static_cast<ProtectedStep*>(a);return s.product->Step(g,s.now);
    }
};
constexpr uint32_t kProtectedBudgetUs=10000000u, kProtectedInferenceUs=2000000u;
constexpr uint32_t kProtectedBytes=256u*1024u;
bool ProtectedAlive(kos::process::Scheduler& scheduler,uint32_t child,uint32_t began) {
    return scheduler.GpuComputeAlive(child) && uint32_t(NowUs()-began)<kProtectedBudgetUs;
}
int32_t ProtectedError(Gpu3dResult x) {
    switch(x) {
        case Gpu3dResult::Ok:return KOS_SC_OK;
        case Gpu3dResult::NotReady:return KOS_SC_E_UNAVAILABLE;
        case Gpu3dResult::NoMemory:return KOS_SC_E_MEMORY;
        case Gpu3dResult::TooMany:return KOS_SC_E_CAPACITY;
        case Gpu3dResult::Late:return KOS_SC_E_TIMEOUT;
        default:return KOS_SC_E_IO;
    }
}
Gpu3dResult ProtectedInference(LayerProduct& product,kos::process::Scheduler& scheduler,
    uint32_t child,uint32_t began,kos_gpu_compute_reply_t& res) {
    ProtectedStep step{&product,NowUs(),kProtectedInferenceUs};
    Gpu3dResult r=Gpu3dResult::Busy;
    bool initial=true;
    const uint32_t inference_start=step.now;
    while(ProtectedAlive(scheduler,child,began)) {
        const uint32_t at=NowUs(); step.now=at;
        const bool got=VirtioGpuDriver::TryWith3d(initial?ProtectedStep::Begin:ProtectedStep::Next,&step,5000,&r);
        const uint32_t elapsed=NowUs()-at;
        if(elapsed>res.max_step_us)res.max_step_us=elapsed;
        if(got) {
            if(initial && r==Gpu3dResult::Ok && product.Running())initial=false;
            else if(r!=Gpu3dResult::Pending&&r!=Gpu3dResult::Busy)return r;
            else if(r==Gpu3dResult::Pending)initial=false;
        }
        if(uint32_t(NowUs()-inference_start)>=kProtectedInferenceUs)break;
        kos::process::SchedulerAPI::SleepThread(1);
    }
    product.Cancel();
    return Gpu3dResult::Late;
}
void ProtectedMatrixRun(const kos_gpu_compute_request_t& req,kos_gpu_compute_reply_t& res,
    kos::process::Scheduler& scheduler,uint32_t child,bool device,uint32_t began) {
    if(!device)return; // private Ring 3 CPU reference is the fallback
    ProtectedMatrix m{{},req};
    const uint32_t start=NowUs();
    auto r=VirtioGpuDriver::With3d(ProtectedMatrix::Open,&m);
    uint32_t remaining=Allowance();if(remaining>kProtectedBytes)remaining=kProtectedBytes;
    for(uint32_t k=0;k<req.layers && r==Gpu3dResult::Ok;++k) {
        if(!ProtectedAlive(scheduler,child,began)){r=Gpu3dResult::Late;break;}
        const uint32_t bytes=m.product.LayerBytes(k);
        if(bytes>remaining){r=Gpu3dResult::NoMemory;break;}
        r=m.product.LoadWeights(VirtioGpuDriver::With3d,k,ProtectedMatrix::Rows,&m,remaining);
        if(r==Gpu3dResult::Ok){remaining-=bytes;res.bytes+=bytes;}
    }
    m.product.FreeStage(VirtioGpuDriver::With3d);
    res.load_us=NowUs()-start;
    for(uint32_t n=0;n<req.runs && r==Gpu3dResult::Ok;++n) {
        if(!ProtectedAlive(scheduler,child,began)){r=Gpu3dResult::Late;break;}
        for(uint32_t i=0;i<req.side;++i)m.product.Input()[i]=kos_gpu_compute_input(req.seed,i);
        const uint32_t at=NowUs();
        r=ProtectedInference(m.product,scheduler,child,began,res);
        res.gpu_us+=NowUs()-at;
        if(r==Gpu3dResult::Ok) {
            const auto* out=m.product.Output();
            for(uint32_t i=0;i<req.side;++i) {
                union {float f;uint32_t u;} bits;bits.f=out[i];res.output[i]=bits.u;
            }
            res.count=req.side;++res.runs;
        }
        // Latency probe samples independent periodic inferences, not a
        // continuous load or quota adjustment. Yield between samples and
        // check cancellation; do not include the gap in GPU time.
        if(req.mode==KOS_GPU_COMPUTE_LATENCY && n+1<req.runs && r==Gpu3dResult::Ok)
            for(unsigned tick=0;tick<20;++tick) {
                if(!ProtectedAlive(scheduler,child,began)){r=Gpu3dResult::Late;break;}
                kos::process::SchedulerAPI::SleepThread(1);
            }
    }
    if(req.mode==KOS_GPU_COMPUTE_MEMORY)for(uint32_t k=0;k<req.layers && r==Gpu3dResult::Ok;++k) {
        if(!ProtectedAlive(scheduler,child,began)){r=Gpu3dResult::Late;break;}
        r=m.product.CheckWeights(VirtioGpuDriver::With3d,k);
        if(r==Gpu3dResult::Ok)++res.intact;
    }
    VirtioGpuDriver::With3d(ProtectedMatrix::Close,&m);
    res.closed=1;
    res.status=ProtectedError(r);
    if(r==Gpu3dResult::Ok) {res.backend=KOS_GPU_COMPUTE_VIRGL;res.gpu_us/=req.runs;}
}
void ProtectedModelRun(const kos_gpu_compute_request_t& req,kos_gpu_compute_reply_t& res,
    kos::process::Scheduler& scheduler,uint32_t child,bool device,uint32_t began) {
    // The test net is private; never the scheduler's weights, input, or action.
    ProtectedModel m{};
    const uint32_t widths[]={cm::kInputs,req.side,cm::kOutputs};
    float storage[512],scratch[64],features[cm::kInputs];
    if(!MakeTestNet(widths,3,req.seed,storage,512,m.net)){res.status=KOS_SC_E_ARGUMENT;return;}
    MakeTestFeatures(req.seed,features);
    const uint32_t start=NowUs();
    cm::Decision cpu{};
    for(uint32_t n=0;n<req.runs;++n)cpu=cm::InferNet(m.net,features,scratch,64);
    res.cpu_us=(NowUs()-start)/req.runs;
    if(!cpu.proposed){res.status=KOS_SC_E_IO;return;}
    if(!device){res.runs=req.runs;return;}
    auto r=VirtioGpuDriver::With3d(ProtectedModel::Open,&m);
    if(r==Gpu3dResult::Ok) {
        const uint32_t at=NowUs();uint32_t bytes=Allowance();
        if(bytes>kProtectedBytes)bytes=kProtectedBytes;
        r=m.product.Load(VirtioGpuDriver::With3d,bytes);
        res.load_us=NowUs()-at;res.bytes=m.product.DeviceBytes();
    }
    for(uint32_t n=0;n<req.runs&&r==Gpu3dResult::Ok;++n) {
        if(!ProtectedAlive(scheduler,child,began)){r=Gpu3dResult::Late;break;}
        if(!m.product.SetInput(features)){r=Gpu3dResult::BadArgs;break;}
        // SetInput prepares the product; use the existing asynchronous layer
        // contract, then compare scores with the pure CPU model contract.
        const uint32_t at=NowUs();
        r=ProtectedInference(m.product.Product(),scheduler,child,began,res);
        res.gpu_us+=NowUs()-at;
        if(r==Gpu3dResult::Ok) {
            const auto cmp=CompareScores(m.product.Decide(),cpu);
            if(cmp.error_e9>res.error_e9)res.error_e9=cmp.error_e9;
            if(!cmp.agree){r=Gpu3dResult::Mismatch;break;}
            ++res.runs;
        }
    }
    VirtioGpuDriver::With3d(ProtectedModel::Close,&m);
    res.closed=1;res.status=ProtectedError(r);
    if(r==Gpu3dResult::Ok){res.backend=KOS_GPU_COMPUTE_VIRGL;res.gpu_us/=req.runs;}
}
}

void PumpProtectedGpuCompute(kos::process::Scheduler& scheduler,uint32_t child) {
    kos_gpu_compute_request_t req{};
    if(!scheduler.TakeGpuCompute(child,req))return;
    kos_gpu_compute_reply_t reply{};
    reply.size=sizeof(reply);reply.mode=req.mode;reply.closed=1;
    kos_gpu_info_t info{};info.struct_size=sizeof(info);
    const bool ready=VirtioGpuDriver::Query(&info)==0 &&
        info.state==KOS_GPU_READY_3D && VirtioGpuDriver::GetVirgl().caps.float_textures;
    reply.host=info.host;
    const uint32_t began=NowUs();
    if(req.mode==KOS_GPU_COMPUTE_MODEL)ProtectedModelRun(req,reply,scheduler,child,ready,began);
    else ProtectedMatrixRun(req,reply,scheduler,child,ready,began);
    scheduler.CompleteGpuCompute(child,reply);
}

}} // namespace kos::ui
