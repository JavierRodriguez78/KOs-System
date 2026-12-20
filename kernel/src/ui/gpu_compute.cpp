// "gpucompute" (#273): see include/ui/gpu_compute.hpp and kernel/docs/gpu_compute.md.

#include <ui/gpu_compute.hpp>
#include <drivers/gpu/virgl_compute.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/heap.hpp>
#include <net/netstack.hpp>
#include <lib/serial.hpp>
#include <lib/stdio.hpp>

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
Gpu3dResult WeightsStep(Gpu3d& g, void* a) { return g_product.UploadWeights(g, *(uint32_t*)a); }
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

struct Times { uint32_t upload, first, send, wait, read, total, cpu, error_e9; bool right; };

Gpu3dResult Measure(const Size& z, float* work, Times* t) {
    uint32_t seed = z.side * 31 + z.layers;
    const float* weights[LayerProduct::kMaxLayers] = {};
    for (uint32_t k = 0; k < z.layers; ++k) {
        float* w = g_product.Weights(k);
        for (uint32_t i = 0; i < z.side * z.side; ++i) w[i] = Random(seed) * z.scale;
        weights[k] = w;
    }
    for (uint32_t i = 0; i < z.side; ++i) g_product.Input()[i] = (Random(seed) + 1) * 0.5f;

    uint32_t at = NowUs();
    Gpu3dResult r = Gpu3dResult::Ok;
    for (uint32_t k = 0; k < z.layers && r == Gpu3dResult::Ok; ++k) r = Do(WeightsStep, &k);
    if (r == Gpu3dResult::Ok) r = Do(WaitStep);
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
        want = LayerProductCpu(weights, z.side, z.layers, g_product.Input(), work);
        v[0][i] = NowUs() - at;
    }
    t->cpu = Median(v[0], kCpuRuns);

    float most = 0, off = 0;
    bool numbers = true;
    for (uint32_t i = 0; i < z.side; ++i) {
        const float got = g_product.Output()[i], d = got > want[i] ? got - want[i] : want[i] - got;
        if (!(got - got == 0)) numbers = false;     // NaN or infinite
        if (want[i] > most) most = want[i];
        if (d > off) off = d;
    }
    t->right = numbers && most > 0 && off <= most * kTolerance;
    t->error_e9 = !numbers || !(most > 0) || off > most ? 1000000000u : (uint32_t)(off / most * 1e9f);
    return Gpu3dResult::Ok;
}

} // namespace

void RunGpuCompute(void (*sink)(void* ctx, const char* line), void* ctx) {
    char line[256];
    const auto say = [&] {
        sink(ctx, line);
        kos::lib::serial_write(line);
        kos::lib::serial_write("\n");
    };
    if (__atomic_exchange_n(&g_taken, 1u, __ATOMIC_ACQUIRE)) { sink(ctx, "gpucompute: already running"); return; }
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
    else if (!(work = (float*)kos::memory::Heap::Alloc(2 * LayerProduct::kMaxSide * sizeof(float), 16)))
        kos::sys::snprintf(line, sizeof line, "gpucompute: no memory");
    if (!work) {
        say();
    } else {
        for (const Size& z : kSizes) {
            ++tried;
            Times t = {};
            Step s = { z.side, z.layers };
            Gpu3dResult r = Do(OpenStep, &s);
            if (r == Gpu3dResult::Ok) {
                r = Measure(z, work, &t);
                Do(CloseStep);
            }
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
}

}} // namespace kos::ui
