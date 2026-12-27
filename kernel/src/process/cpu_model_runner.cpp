// The adaptive service's model file on the GPU or the CPU (#278). See
// include/process/cpu_model_runner.hpp and kernel/docs/cpu_adaptive.md#gpu-or-cpu.
#include <process/affinity.hpp>
#include <process/cpu0.hpp>
#include <process/cpu_model_runner.hpp>
#include <process/cpu_model_file.hpp>
#include <process/scheduler.hpp>
#include <drivers/gpu/virgl_model.hpp>
#include <drivers/gpu/virgl_memory.hpp>
#include <drivers/gpu/model_gpu.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <console/logger.hpp>
#include <fs/filesystem.hpp>
#include <memory/heap.hpp>
#include <net/netstack.hpp>
#include <lib/stdio.hpp>

namespace smp = kos::arch::x86::smp;
namespace cm = kos::process::cpumodel;
namespace vg = kos::drivers::gpu::virtio_gpu;
using kos::console::Logger;
using kos::drivers::gpu::virtio_gpu::Gpu3d;
using kos::drivers::gpu::virtio_gpu::Gpu3dResult;
using kos::drivers::gpu::virtio_gpu::VirtioGpuDriver;

namespace kos { namespace process { namespace adaptive { namespace filemodel {

namespace {

constexpr uint32_t kLoaderStack = 16384;
constexpr uint32_t kLockWaitUs = 200;        // spinning for the 3D lock at each call: then a sleep
constexpr uint32_t kCheckWaitMs = 10000;     // for the GPU's boot check to end
constexpr uint32_t kTimings = 5;             // timed inferences when loaded; the fastest counts

uint32_t NowUs() { return (uint32_t)kos::net::stack::NowUs(); }

enum class Job : uint8_t { Full, Gpu };

// ---- Shared with the loader, under g_lock --------------------------------------
smp::SpinLock g_lock;
char g_path[kPathMax];
cm::Status g_status = cm::Status::NoModel;
GpuSide g_side = GpuSide::NoDevice;
bool g_cpu_ok = false, g_worth = false;
uint32_t g_params = 0, g_version = 0, g_ram_bytes = 0, g_gpu_bytes = 0, g_cpu_us = 0, g_gpu_us = 0;
uint8_t g_trained = 0;
bool g_alive = false, g_cancel = false, g_load_failed = false;
Job g_job = Job::Full;
RunMode g_mode = RunMode::Auto;
bool g_mode_pending = false, g_fault = false;
// What the service did last, for Get()
Where g_where = Where::None;
PlaceWhy g_why = PlaceWhy::NoModel;
uint32_t g_wait_us = 0, g_busy_permille = 0;
PlaceTotals g_totals;

// ---- The model: the loader's while it loads, the service's after ---------------
cm::Net g_net;
float* g_storage = nullptr;                  // the model, the service's scratch, the loader's
uint32_t g_scratch_floats = 0;
vg::ModelProduct g_product;                  // too large for a stack

// ---- The service thread's only ----------------------------------------------------
Placement g_place;
uint32_t g_busy_at = 0, g_busy_last = 0;
GpuSide g_seen_side = GpuSide::NoDevice;     // a new side starts the busy window again
bool g_logged = false;
Where g_logged_where = Where::None;

float* service_scratch() { return g_storage + g_net.header.StorageFloats(); }
float* loader_scratch() { return service_scratch() + g_scratch_floats; }

// ---- The device's steps --------------------------------------------------------------
struct Limit { uint32_t us; };
Gpu3dResult OpenStep(Gpu3d& g, void*) { return g_product.Open(g, g_net); }
Gpu3dResult CloseStep(Gpu3d& g, void*) { g_product.Close(g); return Gpu3dResult::Ok; }
Gpu3dResult StartStep(Gpu3d& g, void*) { return g_product.Start(g); }
Gpu3dResult ReadStep(Gpu3d& g, void*) { return g_product.Read(g); }
Gpu3dResult BeginStep(Gpu3d& g, void* a) { return g_product.Begin(g, NowUs(), ((Limit*)a)->us); }
Gpu3dResult NextStep(Gpu3d& g, void*) { return g_product.Step(g, NowUs()); }

// One inference on the device without waiting: TryWith3d, and sleeps in
// between. `cpu_us`: the time in the calls, which is the CPU's
Gpu3dResult Posted(const float f[cm::kInputs], uint32_t& cpu_us, uint32_t& wall_us) {
    const uint32_t at = NowUs();
    cpu_us = wall_us = 0;
    if (!g_product.SetInput(f)) return Gpu3dResult::Ok;   // not finite: Decide says so, nothing sent
    Gpu3dResult r = Gpu3dResult::Busy;
    const auto call = [&](Gpu3dResult (*fn)(Gpu3d&, void*), void* arg) {
        const uint32_t t = NowUs();
        const bool got = VirtioGpuDriver::TryWith3d(fn, arg, kLockWaitUs, &r);
        cpu_us += NowUs() - t;
        return got;
    };
    Limit limit = { kGpuLimitUs };
    while (!call(BeginStep, &limit)) {
        if (NowUs() - at > kGpuLimitUs) { wall_us = NowUs() - at; return Gpu3dResult::Busy; }
        SchedulerAPI::SleepThread(1);
    }
    if (r == Gpu3dResult::Ok) {
        bool fault = false;
        {
            const uint32_t fl = smp::SpinLockIrqSave(g_lock);
            fault = g_fault;
            g_fault = false;
            smp::SpinUnlockIrqRestore(g_lock, fl);
        }
        if (fault) VirtioGpuDriver::Abandon("cpuadapt fault gpu: lost midway on purpose");
        for (;;) {
            SchedulerAPI::SleepThread(1);
            if (!call(NextStep, nullptr)) {
                if (NowUs() - at > 2 * kGpuLimitUs) { g_product.Product().Cancel(); r = Gpu3dResult::Late; break; }
                continue;
            }
            if (r != Gpu3dResult::Pending) break;
        }
    }
    wall_us = NowUs() - at;
    return r;
}

// ---- Loading ---------------------------------------------------------------------------
struct DiskFile { const int8_t* path; };

int32_t read_disk(void* ctx, uint32_t offset, uint8_t* out, uint32_t len) {
    uint32_t size = 0;
    return kos::fs::g_fs_ptr ? kos::fs::g_fs_ptr->ReadAt(((DiskFile*)ctx)->path, offset, out, len, &size) : -1;
}

// Frees what the model holds. The device's part only when it answers
void drop_all() {
    if (g_product.IsOpen()) VirtioGpuDriver::With3d(CloseStep, nullptr);
    if (g_storage) kos::memory::Heap::Free(g_storage);
    g_storage = nullptr;
    g_net = cm::Net{};
}

// The file into new memory: the model and two scratches
cm::Status read_file() {
    // FAT32 and ATA are CPU 0 services; the loader runs on any CPU (#321)
    kos::process::Cpu0Scope cpu0;
    DiskFile disk = { (const int8_t*)g_path };
    cm::Source src;
    src.ctx = &disk;
    src.read = read_disk;
    uint32_t size = 0;
    uint8_t probe;
    if (!kos::fs::g_fs_ptr || kos::fs::g_fs_ptr->ReadAt(disk.path, 0, &probe, 1, &size) < 0) return cm::Status::ReadError;
    src.size = size;
    cm::FileHeader h;
    cm::Status st = cm::ReadHeader(src, h);
    if (st != cm::Status::Ok) return st;
    const uint32_t floats = h.StorageFloats() + 2 * h.ScratchFloats();
    float* storage = (float*)kos::memory::Heap::Alloc(floats * 4, 16);
    if (!storage) return cm::Status::NoMemory;
    st = cm::LoadNet(src, storage, h.StorageFloats(), g_net);
    if (st != cm::Status::Ok) { kos::memory::Heap::Free(storage); g_net = cm::Net{}; return st; }
    g_storage = storage;
    g_scratch_floats = h.ScratchFloats();
    return st;
}

bool cancelled() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool c = g_cancel;
    smp::SpinUnlockIrqRestore(g_lock, f);
    return c;
}

// On the device, checked against the CPU and timed. The side it ends in
GpuSide load_gpu(uint32_t cpu_us, char* note, uint32_t size) {
    namespace mg = kos::drivers::gpu::modelgpu;
    for (uint32_t ms = 0; ms < kCheckWaitMs && (mg::GetState() == mg::State::NotChecked || mg::GetState() == mg::State::Checking); ms += 100)
        SchedulerAPI::SleepThread(100);
    if (!mg::Ready()) { kos::sys::snprintf(note, size, "boot check %s", mg::StateName(mg::GetState())); return GpuSide::NoDevice; }
    if (g_product.IsOpen()) VirtioGpuDriver::With3d(CloseStep, nullptr);
    Gpu3dResult r = VirtioGpuDriver::With3d(OpenStep, nullptr);
    if (r == Gpu3dResult::Ok) r = g_product.Load(VirtioGpuDriver::With3d, vg::WeightsAllowance(VirtioGpuDriver::Memory()));
    const auto failed = [&](const char* at) {
        kos::sys::snprintf(note, size, "%s at %s", vg::Gpu3dResultName(r), at);
        VirtioGpuDriver::With3d(CloseStep, nullptr);
        if (r == Gpu3dResult::NoMemory) return GpuSide::NoRoom;
        return VirtioGpuDriver::Ready3d() ? GpuSide::Failed : GpuSide::Lost;
    };
    if (r != Gpu3dResult::Ok) return failed("load");
    // The same scores as the CPU: at the normalization's centre and two more
    for (uint32_t i = 0; i < 3; ++i) {
        float f[cm::kInputs];
        if (i == 0) for (uint32_t k = 0; k < cm::kInputs; ++k) f[k] = g_net.Mean()[k];
        else vg::MakeTestFeatures(i, f);
        if (!g_product.SetInput(f)) { r = Gpu3dResult::BadArgs; return failed("input"); }
        r = VirtioGpuDriver::With3d(StartStep, nullptr);
        if (r == Gpu3dResult::Ok) r = VirtioGpuDriver::With3d(ReadStep, nullptr);
        if (r != Gpu3dResult::Ok) return failed("check");
        const vg::ScoreCompare c = vg::CompareScores(g_product.Decide(), cm::InferNet(g_net, f, loader_scratch(), g_scratch_floats));
        if (!c.agree) {
            kos::sys::snprintf(note, size, "scores differ by %u e-9", c.error_e9);
            VirtioGpuDriver::With3d(CloseStep, nullptr);
            return GpuSide::Wrong;
        }
    }
    // What an inference without waiting costs the CPU
    uint32_t best = ~0u, wall = 0;
    for (uint32_t i = 0; i < kTimings; ++i) {
        float f[cm::kInputs];
        vg::MakeTestFeatures(10 + i, f);
        uint32_t cpu = 0;
        r = Posted(f, cpu, wall);
        if (r != Gpu3dResult::Ok) return failed("timing");
        if (cpu < best) best = cpu;
    }
    const bool worth = cpu_us >= kGpuGain * best;
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_gpu_us = best;
    g_worth = worth;
    g_gpu_bytes = g_product.DeviceBytes();
    smp::SpinUnlockIrqRestore(g_lock, f);
    kos::sys::snprintf(note, size, "%u KiB on the device, the CPU's scores, %u us of CPU an inference (%u us waiting)",
                       (g_product.DeviceBytes() + 1023) / 1024, best, wall);
    return GpuSide::Ready;
}

void loader_entry() {
    char line[200], note[120];
    Job job;
    {
        const uint32_t f = smp::SpinLockIrqSave(g_lock);
        job = g_job;
        smp::SpinUnlockIrqRestore(g_lock, f);
    }
    bool ok = true;
    bool cpu_ok;
    uint32_t cpu_us;
    {
        const uint32_t f = smp::SpinLockIrqSave(g_lock);
        cpu_ok = g_cpu_ok;
        cpu_us = g_cpu_us;
        smp::SpinUnlockIrqRestore(g_lock, f);
    }
    if (job == Job::Full || !g_storage) {
        const cm::Status st = read_file();
        if (st != cm::Status::Ok) {
            ok = false;
            const uint32_t f = smp::SpinLockIrqSave(g_lock);
            if (job == Job::Full) g_status = st;
            else { g_side = GpuSide::Failed; g_load_failed = true; }
            smp::SpinUnlockIrqRestore(g_lock, f);
            kos::sys::snprintf(line, sizeof line, "CPU adaptive service: model file %s not loaded: %s", g_path, Name(st));
            Logger::Log(line);
        }
    }
    if (ok && job == Job::Full) {
        // Timed on the CPU, at the normalization's centre; the fastest of a few
        float f[cm::kInputs];
        for (uint32_t k = 0; k < cm::kInputs; ++k) f[k] = g_net.Mean()[k];
        cpu_us = ~0u;
        for (uint32_t i = 0; i < kTimings; ++i) {
            const uint32_t at = NowUs();
            cm::InferNet(g_net, f, loader_scratch(), g_scratch_floats);
            const uint32_t us = NowUs() - at;
            if (us < cpu_us) cpu_us = us;
            if (us > 20 * kCpuMaxUs) break;
        }
        cpu_ok = cpu_us <= kCpuMaxUs;
        const uint32_t fl = smp::SpinLockIrqSave(g_lock);
        g_cpu_us = cpu_us;
        g_cpu_ok = cpu_ok;
        g_params = g_net.header.params;
        g_version = g_net.header.model_version;
        g_trained = g_net.header.trained;
        g_ram_bytes = (g_net.header.StorageFloats() + 2 * g_scratch_floats) * 4;
        g_side = GpuSide::Loading;
        if (!g_cancel) g_status = cm::Status::Ok;        // the CPU may run it from here
        smp::SpinUnlockIrqRestore(g_lock, fl);
        kos::sys::snprintf(line, sizeof line, "CPU adaptive service: model file %s, %u parameters, %u us on the CPU%s",
                           g_path, g_net.header.params, cpu_us, cpu_ok ? "" : ": too slow for the CPU");
        Logger::Log(line);
    }
    if (ok && !cancelled()) {
        note[0] = 0;
        const GpuSide side = load_gpu(cpu_us, note, sizeof note);
        const uint32_t f = smp::SpinLockIrqSave(g_lock);
        g_side = side;
        if (side == GpuSide::Failed) g_load_failed = true;
        if (side != GpuSide::Ready) g_gpu_bytes = 0;
        smp::SpinUnlockIrqRestore(g_lock, f);
        kos::sys::snprintf(line, sizeof line, "CPU adaptive service: model on the GPU: %s (%s)", Name(side), note);
        Logger::Log(line);
        // Too slow for the CPU: its copy in RAM is of no use. A reload reads the file again
        if (!cpu_ok && g_storage) {
            kos::memory::Heap::Free(g_storage);
            g_storage = nullptr;
            g_net.valid = false;
            g_net.data = nullptr;
            const uint32_t f2 = smp::SpinLockIrqSave(g_lock);
            g_ram_bytes = 0;
            smp::SpinUnlockIrqRestore(g_lock, f2);
        }
    }
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool cancel = g_cancel;
    smp::SpinUnlockIrqRestore(g_lock, f);
    if (cancel) drop_all();
    const uint32_t f2 = smp::SpinLockIrqSave(g_lock);
    if (cancel) {
        g_status = cm::Status::NoModel;
        g_ram_bytes = g_gpu_bytes = 0;
        g_cancel = false;
    }
    g_alive = false;
    smp::SpinUnlockIrqRestore(g_lock, f2);
}

bool start_loader(Job job) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    if (g_alive) { smp::SpinUnlockIrqRestore(g_lock, f); return false; }
    g_alive = true;
    g_cancel = false;
    g_job = job;
    if (job == Job::Gpu) g_side = GpuSide::Loading;
    smp::SpinUnlockIrqRestore(g_lock, f);
    // Normal priority on any CPU: reading and checking may take a while
    if (g_scheduler && g_scheduler->CreateTask((void*)&loader_entry, kLoaderStack, PRIORITY_NORMAL, "cpu-model-load", nullptr, kos::process::affinity::kAny))
        return true;
    const uint32_t f2 = smp::SpinLockIrqSave(g_lock);
    g_alive = false;
    if (job == Job::Full) g_status = cm::Status::NoMemory;
    else { g_side = GpuSide::Failed; g_load_failed = true; }
    smp::SpinUnlockIrqRestore(g_lock, f2);
    return false;
}

// ---- The service's inferences ------------------------------------------------------------
GpuFail failure(Gpu3dResult r) {
    if (!VirtioGpuDriver::Ready3d()) return GpuFail::Lost;
    return r == Gpu3dResult::Busy || r == Gpu3dResult::Late ? GpuFail::Busy : GpuFail::Error;
}

class Runner final : public ExternalModel {
public:
    cm::Status Status() const override {
        const uint32_t f = smp::SpinLockIrqSave(g_lock);
        const cm::Status s = g_status;
        smp::SpinUnlockIrqRestore(g_lock, f);
        return s;
    }
    uint32_t Version() const override { return g_version; }
    uint8_t Trained() const override { return g_trained; }
    cm::Decision Infer(const float features[cm::kInputs], Record& out) override;
};
Runner g_runner;

cm::Decision Runner::Infer(const float features[cm::kInputs], Record& out) {
    PlaceInput in;
    bool load_failed;
    {
        const uint32_t f = smp::SpinLockIrqSave(g_lock);
        if (g_mode_pending) { g_place.SetMode(g_mode); g_mode_pending = false; }
        in.gpu = g_side;
        in.cpu_ok = g_cpu_ok && g_storage;
        in.worth = g_worth;
        load_failed = g_load_failed;
        g_load_failed = false;
        smp::SpinUnlockIrqRestore(g_lock, f);
    }
    if (load_failed) g_place.LoadFailed();
    // KOs's own 3D work since the last inference; the posted inferences are
    // not in it, and the window starts again when the GPU's side changes (a load is ours)
    if (in.gpu != g_seen_side) { g_seen_side = in.gpu; g_busy_at = 0; }
    const uint32_t now = NowUs(), busy = VirtioGpuDriver::BusyUs();
    uint32_t busy_permille = 0;
    if (g_busy_at && now != g_busy_at) {
        const uint32_t wall = now - g_busy_at, used = busy - g_busy_last;
        busy_permille = used >= wall ? 1000 : (uint32_t)((uint64_t)used * 1000 / wall);
    }
    g_busy_at = now;
    g_busy_last = busy;
    in.busy = busy_permille >= kBusyPermille;

    PlaceWhy why;
    bool retry;
    Where w = g_place.Choose(in, why, retry);
    if (retry) start_loader(Job::Gpu);
    cm::Decision d;
    uint32_t wait = 0;
    if (w == Where::Gpu) {
        uint32_t cpu = 0, wall = 0;
        const Gpu3dResult r = Posted(features, cpu, wall);
        wait = wall > cpu ? wall - cpu : 0;
        if (r == Gpu3dResult::Ok) {
            d = g_product.Decide();
            const uint32_t f = smp::SpinLockIrqSave(g_lock);
            g_wait_us = wall;
            smp::SpinUnlockIrqRestore(g_lock, f);
        } else {
            const GpuFail kind = failure(r);
            if (kind != GpuFail::Busy) {
                const uint32_t f = smp::SpinLockIrqSave(g_lock);
                g_side = kind == GpuFail::Lost ? GpuSide::Lost : GpuSide::Failed;
                if (kind == GpuFail::Lost) g_gpu_bytes = 0;       // nothing is left on a reset device
                smp::SpinUnlockIrqRestore(g_lock, f);
            }
            w = g_place.Fallback(kind, in.cpu_ok, why);
            char line[160];
            kos::sys::snprintf(line, sizeof line, "CPU adaptive service: the GPU gave no scores (%s, %s): %s", vg::Gpu3dResultName(r),
                               Name(why), w == Where::Cpu ? "computed on the CPU" : "not run");
            Logger::Log(line);
        }
    }
    if (w == Where::Cpu) d = cm::InferNet(g_net, features, service_scratch(), g_scratch_floats);
    if (w == Where::None) { d = cm::Decision{}; d.status = cm::Status::NotRun; }
    out.run = w;
    out.place = why;
    out.wait_us = wait;
    out.gpu_busy_permille = busy_permille;
    if (!g_logged || w != g_logged_where) {
        char line[120];
        kos::sys::snprintf(line, sizeof line, "CPU adaptive service: model %s (%s)",
                           w == Where::Gpu ? "on the GPU" : w == Where::Cpu ? "on the CPU" : "not run, the rule decides", Name(why));
        Logger::Log(line);
        g_logged = true;
        g_logged_where = w;
    }
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_where = w;
    g_why = why;
    g_busy_permille = busy_permille;
    g_totals = g_place.Sum();
    smp::SpinUnlockIrqRestore(g_lock, f);
    return d;
}

}  // namespace

ExternalModel& Model() { return g_runner; }

bool Load(const char* path) {
    {
        const uint32_t f = smp::SpinLockIrqSave(g_lock);
        const bool busy = g_alive;
        smp::SpinUnlockIrqRestore(g_lock, f);
        if (busy) return false;
    }
    drop_all();
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    uint32_t n = 0;
    for (; path[n] && n + 1 < kPathMax; ++n) g_path[n] = path[n];
    g_path[n] = 0;
    g_status = cm::Status::Loading;
    g_side = GpuSide::Loading;
    g_cpu_ok = g_worth = g_load_failed = false;
    g_params = g_version = g_ram_bytes = g_gpu_bytes = g_cpu_us = g_gpu_us = g_wait_us = g_busy_permille = 0;
    g_trained = 0;
    g_where = Where::None;
    g_why = PlaceWhy::Loading;
    g_totals = PlaceTotals{};
    g_place.Reset();
    g_place.SetMode(g_mode);
    g_mode_pending = false;
    g_busy_at = 0;
    g_logged = false;
    smp::SpinUnlockIrqRestore(g_lock, f);
    start_loader(Job::Full);
    return true;
}

void Clear() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool alive = g_alive;
    if (alive) g_cancel = true;               // the loader frees it all
    g_status = cm::Status::NoModel;
    g_path[0] = 0;
    g_where = Where::None;
    g_why = PlaceWhy::NoModel;
    smp::SpinUnlockIrqRestore(g_lock, f);
    if (alive) return;
    drop_all();
    const uint32_t f2 = smp::SpinLockIrqSave(g_lock);
    g_ram_bytes = g_gpu_bytes = 0;
    g_side = GpuSide::NoDevice;
    smp::SpinUnlockIrqRestore(g_lock, f2);
}

void SetMode(RunMode m) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_mode = m;
    g_mode_pending = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

void InjectFault() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_fault = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

void Get(Info& out) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    for (uint32_t i = 0; i < kPathMax; ++i) out.path[i] = g_path[i];
    out.status = g_status;
    out.mode = g_mode;
    out.where = g_where;
    out.why = g_why;
    out.gpu = g_side;
    out.cpu_ok = g_cpu_ok;
    out.worth = g_worth;
    out.params = g_params;
    out.ram_bytes = g_ram_bytes;
    out.gpu_bytes = g_gpu_bytes;
    out.cpu_us = g_cpu_us;
    out.gpu_us = g_gpu_us;
    out.gpu_wait_us = g_wait_us;
    out.busy_permille = g_busy_permille;
    out.totals = g_totals;
    smp::SpinUnlockIrqRestore(g_lock, f);
    out.host = "-";
    if (vg::VirtioGpuDriver::Ready3d()) {
        const vg::HostRenderer h = vg::VirtioGpuDriver::GetVirgl().host;
        out.host = h == vg::HostRenderer::Software ? "software" : h == vg::HostRenderer::Reported ? "reported" : "unknown";
    }
}

void Format(const Info& i, char* out, uint32_t size) {
    const PlaceTotals& t = i.totals;
    kos::sys::snprintf(out, size,
        "model_file=%s file_status=%s run=%s where=%s place=%s gpu=%s gpu_host=%s cpu_ok=%u worth=%u params=%u "
        "model_ram_kib=%u model_gpu_kib=%u cpu_infer_us=%u gpu_cpu_us=%u gpu_wait_us=%u gpu_busy_pct=%u.%u "
        "on_cpu=%u on_gpu=%u not_run=%u changes=%u to_gpu=%u busy_windows=%u gpu_failures=%u gpu_retries=%u",
        i.path[0] ? i.path : "-", Name(i.status), Name(i.mode), Name(i.where), Name(i.why), Name(i.gpu), i.host,
        (uint32_t)i.cpu_ok, (uint32_t)i.worth, i.params, (i.ram_bytes + 1023) / 1024, (i.gpu_bytes + 1023) / 1024,
        i.cpu_us, i.gpu_us, i.gpu_wait_us, i.busy_permille / 10, i.busy_permille % 10,
        t.cpu, t.gpu, t.none, t.changes, t.to_gpu, t.busy, t.failures, t.retries);
}

}}}}  // namespace kos::process::adaptive::filemodel
