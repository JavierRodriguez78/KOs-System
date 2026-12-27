// The boot check of models on the device (#277). See include/drivers/gpu/model_gpu.hpp.

#include <process/affinity.hpp>
#include <drivers/gpu/model_gpu.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <console/logger.hpp>
#include <memory/heap.hpp>
#include <net/netstack.hpp>
#include <process/scheduler.hpp>
#include <lib/stdio.hpp>

using namespace kos::drivers::gpu::virtio_gpu;
using kos::console::Logger;

namespace kos { namespace drivers { namespace gpu { namespace modelgpu {

namespace {

volatile uint32_t g_state = (uint32_t)State::NotChecked;
volatile uint32_t g_started = 0;
ModelCheckReport g_report;
uint32_t g_us = 0;
ModelProduct g_product;         // too large for the thread's stack

void Set(State s) { __atomic_store_n(&g_state, (uint32_t)s, __ATOMIC_RELEASE); }

void CheckThread() {
    char line[160];
    const VirglCaps& caps = VirtioGpuDriver::GetVirgl().caps;
    if (!VirtioGpuDriver::Ready3d() || !caps.float_textures) {
        Set(State::NoDevice);
        Logger::LogKV("virtio-gpu.models", VirtioGpuDriver::Ready3d() ? "no float textures: the CPU computes" : "no 3D device: the CPU computes");
        return;
    }
    float* storage = (float*)kos::memory::Heap::Alloc(kCheckStorageFloats * sizeof(float), 16);
    float* scratch = (float*)kos::memory::Heap::Alloc(kCheckScratchFloats * sizeof(float), 16);
    const uint32_t t0 = (uint32_t)kos::net::stack::NowUs();
    ModelCheckReport rep;
    if (storage && scratch) {
        CheckModels(VirtioGpuDriver::With3d, g_product, WeightsAllowance(VirtioGpuDriver::Memory()), storage, scratch, &rep);
    } else {
        rep.result = Gpu3dResult::NoMemory;
        rep.step = "memory";
    }
    g_us = (uint32_t)kos::net::stack::NowUs() - t0;
    kos::memory::Heap::Free(storage);
    kos::memory::Heap::Free(scratch);
    g_report = rep;
    if (rep.result == Gpu3dResult::Ok) {
        kos::sys::snprintf(line, sizeof line, "%u models, %u inferences as the CPU's (largest difference %u e-9), only inputs and scores moved; %u us",
                           rep.models, rep.inferences, rep.error_e9, g_us);
        Logger::LogKV("virtio-gpu.models", line);
        Set(State::Ready);
    } else {
        kos::sys::snprintf(line, sizeof line, "%s at %s after %u inferences (difference %u e-9, traffic wrong %u): the CPU computes",
                           Gpu3dResultName(rep.result), rep.step ? rep.step : "?", rep.inferences, rep.error_e9, rep.traffic_wrong);
        Logger::LogKV("virtio-gpu: models not run on the device", line);
        Set(State::Failed);
    }
}

} // namespace

void StartCheck() {
    if (__atomic_exchange_n(&g_started, 1u, __ATOMIC_ACQ_REL)) return;
    if (!VirtioGpuDriver::Ready3d()) {
        Set(State::NoDevice);
        Logger::LogKV("virtio-gpu.models", "no 3D device: the CPU computes");
        return;
    }
    Set(State::Checking);
    // High priority on any CPU: it hardly runs, and each step must follow
    // its wake (gpu_compute.md, "Without waiting for the GPU")
    if (!kos::process::g_scheduler ||
        !kos::process::g_scheduler->CreateTask((void*)&CheckThread, 16384, kos::process::PRIORITY_HIGH, "gpu-model-check", nullptr, kos::process::affinity::kAny)) {
        g_report.result = Gpu3dResult::NoMemory;
        g_report.step = "thread";
        Set(State::Failed);
    }
}

State GetState() { return (State)__atomic_load_n(&g_state, __ATOMIC_ACQUIRE); }
bool Ready() { return GetState() == State::Ready; }
const ModelCheckReport& Report() { return g_report; }

const char* StateName(State s) {
    switch (s) {
    case State::NotChecked: return "not checked";
    case State::Checking: return "checking";
    case State::Ready: return "ready";
    case State::NoDevice: return "no device";
    case State::Failed: return "failed";
    }
    return "?";
}

void Describe(char* out, uint32_t size) {
    const State s = GetState();
    if (s == State::Ready)
        kos::sys::snprintf(out, size, "  models: run on the device; boot check: %u models, %u inferences as the CPU's, %u us",
                           g_report.models, g_report.inferences, g_us);
    else if (s == State::Failed)
        kos::sys::snprintf(out, size, "  models: on the CPU; boot check failed: %s at %s",
                           Gpu3dResultName(g_report.result), g_report.step ? g_report.step : "?");
    else
        kos::sys::snprintf(out, size, "  models: on the CPU (%s)", StateName(s));
}

}}}} // namespace kos::drivers::gpu::modelgpu
