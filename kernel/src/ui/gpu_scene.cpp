// "gpuscene" (#50): see include/ui/gpu_scene.hpp.

#include <ui/gpu_scene.hpp>
#include <ui/app_gfx.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/heap.hpp>
#include <net/netstack.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>

namespace kos { namespace ui {

namespace {

using namespace kos::drivers::gpu::virtio_gpu;
namespace smp = kos::arch::x86::smp;

constexpr uint32_t kFrameMs = 80;
constexpr uint32_t kTurnMs = 12000;     // the cube, once round
constexpr uint32_t kGap = 4;
constexpr uint32_t kW = SceneCheck::kWidth, kH = SceneCheck::kHeight;
constexpr uint32_t kShownBytes = (2 * kW + kGap) * kH * 4;

// One at a time. A thread killed while it shows it cannot close it: the next
// gpuscene does, as gputri
struct Demo {
    uint32_t tid;                       // 0: free
    SceneCheck check;
    uint32_t* work;                     // SceneCheck::kWorkBytes, then kShownBytes
};
Demo g_demo;
smp::SpinLock g_lock;

struct Step { int32_t angle; };
Gpu3dResult OpenStep(Gpu3d& g, void*) { return g_demo.check.Open(g, g_demo.work); }
Gpu3dResult DrawStep(Gpu3d& g, void* a) {
    const Gpu3dResult r = g_demo.check.DrawDevice(g, ((Step*)a)->angle);
    return r == Gpu3dResult::Ok ? g.Fence(g_demo.check.Context()) : r;
}
Gpu3dResult ReadStep(Gpu3d& g, void*) { return g_demo.check.ReadDevice(g); }
Gpu3dResult CloseStep(Gpu3d& g, void*) { g_demo.check.Close(g); return Gpu3dResult::Ok; }

void Release() {
    VirtioGpuDriver::With3d(CloseStep, nullptr);
    if (g_demo.work) kos::memory::Heap::Free(g_demo.work);
    g_demo.work = nullptr;
    const uint32_t flags = smp::SpinLockIrqSave(g_lock);
    g_demo.tid = 0;
    smp::SpinUnlockIrqRestore(g_lock, flags);
}

bool Take(uint32_t tid) {
    auto* sch = kos::process::g_scheduler;
    const uint32_t owner = g_demo.tid;
    if (owner && owner != tid && sch && sch->FindTask(owner)) return false;
    const uint32_t flags = smp::SpinLockIrqSave(g_lock);
    const bool mine = g_demo.tid == owner;
    if (mine) g_demo.tid = tid;
    smp::SpinUnlockIrqRestore(g_lock, flags);
    if (!mine) return false;
    if (!owner) return true;
    Release();                          // what a dead thread left
    return Take(tid);
}

uint32_t NowUs() { return (uint32_t)kos::net::stack::NowUs(); }

struct Out {
    void (*sink)(void*, const char*);
    void* ctx;
    char line[200];
    void Say() { sink(ctx, line); kos::console::Logger::Log(line); }
    void Say(const char* s) { sink(ctx, s); kos::console::Logger::Log(s); }
};

struct Totals { uint32_t frames, wrong, most_moved, device_us, read_us, cpu_us; };

Gpu3dResult Show(int32_t angle, kos_gfx_window_t win, Totals& t, SceneReport* seen, int32_t* shown) {
    Step s = { angle };
    const uint32_t t0 = NowUs();
    Gpu3dResult r = VirtioGpuDriver::With3d(DrawStep, &s);
    if (r != Gpu3dResult::Ok) return r;
    const uint32_t t1 = NowUs();
    r = VirtioGpuDriver::With3d(ReadStep, nullptr);
    if (r != Gpu3dResult::Ok) return r;
    const uint32_t t2 = NowUs();
    g_demo.check.DrawCpu(angle);
    const uint32_t t3 = NowUs();
    g_demo.check.Compare(seen);

    uint32_t* out = g_demo.work + SceneCheck::kWorkBytes / 4;
    uint32_t stride = 0;
    const uint8_t* device = g_demo.check.DevicePixels(&stride);
    const uint32_t* cpu = g_demo.check.CpuPixels();
    for (uint32_t y = 0; y < kH; ++y) {
        const uint32_t* from = (const uint32_t*)(device + y * stride);
        uint32_t* to = out + y * (2 * kW + kGap);
        for (uint32_t x = 0; x < kW; ++x) to[x] = from[x];
        for (uint32_t x = 0; x < kGap; ++x) to[kW + x] = 0xFFFFFF;
        for (uint32_t x = 0; x < kW; ++x) to[kW + kGap + x] = cpu[y * kW + x];
    }
    kos_gfx_surface_t f;
    f.struct_size = sizeof f;
    f.format = KOS_GFX_FORMAT_XRGB8888;
    f.width = 2 * kW + kGap;
    f.height = kH;
    f.stride = f.width * 4;
    f.length = kShownBytes;
    f.pixels = out;
    *shown = appgfx::Present(win, &f);
    ++t.frames;
    t.device_us += t1 - t0;
    t.read_us += t2 - t1;
    t.cpu_us += t3 - t2;
    if (seen->moved > t.most_moved) t.most_moved = seen->moved;
    if (seen->result != Gpu3dResult::Ok) ++t.wrong;
    return r;
}

void Run(Out& out) {
    g_demo.work = (uint32_t*)kos::memory::Heap::Alloc(SceneCheck::kWorkBytes + kShownBytes, 16);
    if (!g_demo.work) { out.Say("gpuscene: no memory"); return; }
    Gpu3dResult r = VirtioGpuDriver::With3d(OpenStep, nullptr);
    if (r != Gpu3dResult::Ok) {
        kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: cannot set the scene up: %s", Gpu3dResultName(r));
        out.Say();
        return;
    }
    kos_gfx_window_desc_t wd = {};
    wd.struct_size = sizeof wd;
    wd.abi_version = KOS_GFX_ABI_VERSION;
    wd.width = 2 * kW + kGap;
    wd.height = kH;
    wd.format = KOS_GFX_FORMAT_XRGB8888;
    kos::sys::snprintf(wd.title, sizeof wd.title, "gpuscene: GPU | CPU");
    kos_gfx_window_t win = KOS_GFX_NO_WINDOW;
    int32_t e = appgfx::Open(&wd, &win);
    if (e != KOS_GFX_OK) {
        if (e == KOS_GFX_E_UNAVAILABLE) out.Say("gpuscene: needs the graphical desktop");
        else {
            kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: cannot open a window (error %d)", e);
            out.Say();
        }
        return;
    }
    const VirglReport& v = VirtioGpuDriver::GetVirgl();
    kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: left, the virtual GPU (host: \"%s\"); right, the CPU renderer",
                       v.caps.renderer[0] ? v.caps.renderer : "-");
    out.Say();

    Totals t = {};
    SceneReport seen = {};
    const uint32_t start = NowUs() / 1000;
    uint32_t last = NowUs();
    bool quit = false, stopped = false, told = false;
    int32_t angle = SceneCheck::kBootAngle;
    r = Show(angle, win, t, &seen, &e);
    if (r == Gpu3dResult::Ok) {
        kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: %u pixels the same, %u moved to a neighbour, %u wrong: %s",
                           seen.same, seen.moved, seen.wrong, seen.result == Gpu3dResult::Ok ? "right" : "NOT RIGHT");
        out.Say();
        out.Say("gpuscene: Space stops it / goes on, Esc closes");
    }
    while (!quit && r == Gpu3dResult::Ok && e == KOS_GFX_OK) {
        kos_gfx_event_t ev;
        const uint32_t busy = (NowUs() - last) / 1000;
        e = appgfx::NextEvent(win, &ev, busy < kFrameMs ? kFrameMs - busy : 1);
        if (e < 0) break;
        if (e > 0) {
            e = KOS_GFX_OK;
            if (ev.type == KOS_GFX_EVENT_CLOSE) quit = true;
            if (ev.type == KOS_GFX_EVENT_KEY_DOWN && !(ev.flags & KOS_GFX_EVF_REPEAT)) {
                if (ev.key == KOS_GFX_KEY_ESCAPE) quit = true;
                if (ev.key == KOS_GFX_KEY_SPACE) stopped = !stopped;
            }
            if (quit || (NowUs() - last) / 1000 < kFrameMs) continue;
        }
        last = NowUs();
        if (stopped) continue;
        angle = (int32_t)(((last / 1000 - start) % (2 * kTurnMs)) * 65536u / kTurnMs);     // two turns: the tilt goes at half speed
        r = Show(angle, win, t, &seen, &e);
        if (r == Gpu3dResult::Ok && seen.result != Gpu3dResult::Ok && !told) {
            told = true;
            kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: NOT RIGHT at angle %d: %u moved, %u wrong, first %u,%u is 0x%x, CPU 0x%x",
                               angle, seen.moved, seen.wrong, seen.bad_x, seen.bad_y, seen.got, seen.want);
            out.Say();
        }
    }
    appgfx::Close(win);

    if (r != Gpu3dResult::Ok) {
        kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: stopped: %s", Gpu3dResultName(r));
        out.Say();
    } else if (e < 0) {
        kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: stopped: window error %d", e);
        out.Say();
    }
    if (!t.frames) return;
    kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: %u frames, %u not right, at most %u pixels moved (of %u)",
                       t.frames, t.wrong, t.most_moved, kW * kH);
    out.Say();
    kos::sys::snprintf(out.line, sizeof out.line, "gpuscene: per frame: GPU draw %u us, read back %u us; CPU draw %u us",
                       t.device_us / t.frames, t.read_us / t.frames, t.cpu_us / t.frames);
    out.Say();
}

} // namespace

void RunGpuScene(void (*sink)(void* ctx, const char* line), void* ctx) {
    Out out = { sink, ctx, {} };
    if (!VirtioGpuDriver::Ready3d()) {
        out.Say("gpuscene: no 3D device, nothing is drawn (gpuinfo says why; QEMU: -device virtio-gpu-gl-pci)");
        return;
    }
    if (!Take(kos::process::SchedulerAPI::GetCurrentThreadId())) { out.Say("gpuscene: already open"); return; }
    Run(out);
    Release();
}

}}
