// "gputri" (#49): see include/ui/gpu_triangle.hpp.

#include <ui/gpu_triangle.hpp>
#include <ui/app_gfx.hpp>
#include <kos/gfx3d.h>
#include <drivers/gpu/virtio_gpu.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <net/netstack.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>

namespace kos { namespace ui {

namespace {

using namespace kos::drivers::gpu::virtio_gpu;
namespace smp = kos::arch::x86::smp;

constexpr uint32_t kFrameMs = 60;       // about 16 frames a second: each one waits for the device with interrupts off
constexpr uint32_t kTurnPerS = 40;      // degrees

// One per window. A thread killed while it shows one (System Process
// Monitor, "End") cannot close it: the desktop removes the window, and the
// next gputri closes the context.
struct Demo {
    uint32_t tid;           // 0: free
    TurningTriangle tri;
};
Demo g_demos[KOS_GFX_MAX_WINDOWS];
smp::SpinLock g_lock;

struct Frame { TurningTriangle* tri; int32_t cos, sin; bool draw; };

Gpu3dResult OpenStep(Gpu3d& g, void* a) { return ((Frame*)a)->tri->Open(g); }
Gpu3dResult RenderStep(Gpu3d& g, void* a) {
    Frame* f = (Frame*)a;
    return f->tri->Render(g, f->cos, f->sin, f->draw);
}
Gpu3dResult ReadStep(Gpu3d& g, void* a) { return ((Frame*)a)->tri->ReadBack(g); }
Gpu3dResult CloseStep(Gpu3d& g, void* a) {
    ((Frame*)a)->tri->Close(g);
    return Gpu3dResult::Ok;
}

void Release(Demo* d) {
    Frame f = { &d->tri, 0, 0, false };
    VirtioGpuDriver::With3d(CloseStep, &f);
    const uint32_t flags = smp::SpinLockIrqSave(g_lock);
    d->tid = 0;
    smp::SpinUnlockIrqRestore(g_lock, flags);
}

Demo* Take(uint32_t tid) {
    auto* sch = kos::process::g_scheduler;
    for (Demo& d : g_demos) {
        const uint32_t owner = d.tid;
        if (!owner || (owner != tid && sch && sch->FindTask(owner))) continue;
        // Its thread is gone: claim it, then close what it left
        const uint32_t flags = smp::SpinLockIrqSave(g_lock);
        const bool mine = d.tid == owner;
        if (mine) d.tid = tid;
        smp::SpinUnlockIrqRestore(g_lock, flags);
        if (mine) Release(&d);
    }
    Demo* got = nullptr;
    const uint32_t flags = smp::SpinLockIrqSave(g_lock);
    for (Demo& d : g_demos) if (!got && !d.tid) { got = &d; d.tid = tid; }
    smp::SpinUnlockIrqRestore(g_lock, flags);
    return got;
}

uint32_t NowUs() { return (uint32_t)kos::net::stack::NowUs(); }

struct Out {
    void (*sink)(void*, const char*);
    void* ctx;
    char line[200];
    void Say() { sink(ctx, line); kos::console::Logger::Log(line); }
    void Say(const char* s) { sink(ctx, s); kos::console::Logger::Log(s); }
};

struct Totals { uint32_t frames, wrong, render_us, read_us, present_us; };

// One frame: drawn by the device, copied back, looked at, shown
Gpu3dResult Show(Frame& f, kos_gfx_window_t win, Totals& t, TurningTriangle::Seen* seen, int32_t* shown) {
    const uint32_t t0 = NowUs();
    Gpu3dResult r = VirtioGpuDriver::With3d(RenderStep, &f);
    if (r != Gpu3dResult::Ok) return r;
    const uint32_t t1 = NowUs();
    r = VirtioGpuDriver::With3d(ReadStep, &f);
    if (r != Gpu3dResult::Ok) return r;
    const uint32_t t2 = NowUs();
    *seen = f.tri->Look(f.draw);
    kos_gfx_surface_t s;
    s.struct_size = sizeof s;
    s.format = KOS_GFX_FORMAT_XRGB8888;
    s.width = TurningTriangle::kWidth;
    s.height = TurningTriangle::kHeight;
    s.stride = TurningTriangle::kWidth * 4;
    s.length = TurningTriangle::kReadBackBytes;
    s.pixels = f.tri->Pixels();
    const uint32_t t3 = NowUs();
    *shown = appgfx::Present(win, &s);
    t.present_us += NowUs() - t3;
    t.render_us += t1 - t0;
    t.read_us += t2 - t1;
    ++t.frames;
    if (!seen->right) ++t.wrong;
    return r;
}

void Run(Demo* d, Out& out) {
    Frame f = { &d->tri, 65536, 0, true };
    Gpu3dResult r = VirtioGpuDriver::With3d(OpenStep, &f);
    if (r != Gpu3dResult::Ok) {
        kos::sys::snprintf(out.line, sizeof out.line, "gputri: cannot set the triangle up: %s", Gpu3dResultName(r));
        out.Say();
        return;
    }
    kos_gfx_window_desc_t wd = {};
    wd.struct_size = sizeof wd;
    wd.abi_version = KOS_GFX_ABI_VERSION;
    wd.width = TurningTriangle::kWidth;
    wd.height = TurningTriangle::kHeight;
    wd.format = KOS_GFX_FORMAT_XRGB8888;
    kos::sys::snprintf(wd.title, sizeof wd.title, "gputri: VirGL (read back)");
    kos_gfx_window_t win = KOS_GFX_NO_WINDOW;
    int32_t e = appgfx::Open(&wd, &win);
    if (e != KOS_GFX_OK) {
        if (e == KOS_GFX_E_UNAVAILABLE) out.Say("gputri: needs the graphical desktop");
        else {
            kos::sys::snprintf(out.line, sizeof out.line, "gputri: cannot open a window (error %d)", e);
            out.Say();
        }
        return;
    }

    const VirglReport& v = VirtioGpuDriver::GetVirgl();
    kos::sys::snprintf(out.line, sizeof out.line, "gputri: drawn by VirGL on the virtual GPU; host renderer \"%s\" (%s)",
                       v.caps.renderer[0] ? v.caps.renderer : "-", HostRendererName(v.host));
    out.Say();

    // The same frame without and with its DRAW_VBO: copies alone show nothing
    Totals t = {};
    TurningTriangle::Seen without = {}, with = {};
    f.draw = false;
    r = Show(f, win, t, &without, &e);
    f.draw = true;
    if (r == Gpu3dResult::Ok && e == KOS_GFX_OK) r = Show(f, win, t, &with, &e);
    if (r == Gpu3dResult::Ok && e == KOS_GFX_OK) {
        kos::sys::snprintf(out.line, sizeof out.line,
                           "gputri: same copies without DRAW_VBO: %u triangle pixels; with it: %u (expected about %u)",
                           without.pixels, with.pixels, TurningTriangle::kArea);
        out.Say();
        out.Say(without.right && with.right
                    ? "gputri: the virtual GPU rasterizes the triangle; KOs only copies the finished picture"
                    : "gputri: WRONG: the pixels are not what the virtual GPU was asked to draw");
        out.Say("gputri: Space leaves DRAW_VBO out / puts it back, Esc closes");
    }

    uint32_t last = NowUs(), angle_us = 0;
    bool quit = false;
    while (!quit && r == Gpu3dResult::Ok && e == KOS_GFX_OK) {
        kos_gfx_event_t ev;
        // Waits for the next frame's time, or an event
        const uint32_t busy = (NowUs() - last) / 1000;
        e = appgfx::NextEvent(win, &ev, busy < kFrameMs ? kFrameMs - busy : 1);
        if (e < 0) break;
        if (e > 0) {
            e = KOS_GFX_OK;
            if (ev.type == KOS_GFX_EVENT_CLOSE) quit = true;
            if (ev.type == KOS_GFX_EVENT_KEY_DOWN && !(ev.flags & KOS_GFX_EVF_REPEAT)) {
                if (ev.key == KOS_GFX_KEY_ESCAPE) quit = true;
                if (ev.key == KOS_GFX_KEY_SPACE) {
                    f.draw = !f.draw;
                    out.Say(f.draw ? "gputri: DRAW_VBO sent again" : "gputri: DRAW_VBO left out, the rest unchanged");
                }
            }
            if (quit || (NowUs() - last) / 1000 < kFrameMs) continue;
        }
        const uint32_t now = NowUs();
        const uint32_t dt = now - last;
        last = now;
        angle_us = (angle_us + (dt < 200000 ? dt : 200000)) % (360u / kTurnPerS * 1000000u);
        const int32_t angle = (int32_t)((angle_us / 1000) * 65536u / (360u / kTurnPerS * 1000u));
        f.cos = kos_g3d_cos(angle);
        f.sin = kos_g3d_sin(angle);
        TurningTriangle::Seen seen;
        r = Show(f, win, t, &seen, &e);
    }
    appgfx::Close(win);

    if (r != Gpu3dResult::Ok) {
        kos::sys::snprintf(out.line, sizeof out.line, "gputri: stopped: %s", Gpu3dResultName(r));
        out.Say();
    } else if (e < 0) {
        kos::sys::snprintf(out.line, sizeof out.line, "gputri: stopped: window error %d", e);
        out.Say();
    }
    if (!t.frames) return;
    kos::sys::snprintf(out.line, sizeof out.line, "gputri: %u frames, %u DRAW_VBO, %u frames with wrong pixels",
                       t.frames, f.tri->Draws(), t.wrong);
    out.Say();
    kos::sys::snprintf(out.line, sizeof out.line,
                       "gputri: per frame: GPU draw %u us, read back %u us (%u KiB, diagnostic only), present %u us",
                       t.render_us / t.frames, t.read_us / t.frames, TurningTriangle::kReadBackBytes / 1024,
                       t.present_us / t.frames);
    out.Say();
}

} // namespace

void RunGpuTriangle(void (*sink)(void* ctx, const char* line), void* ctx) {
    Out out = { sink, ctx, {} };
    if (!VirtioGpuDriver::Ready3d()) {
        out.Say("gputri: no 3D device, nothing is drawn (gpuinfo says why; QEMU: -device virtio-gpu-gl-pci)");
        return;
    }
    Demo* d = Take(kos::process::SchedulerAPI::GetCurrentThreadId());
    if (!d) { out.Say("gputri: too many already open"); return; }
    Run(d, out);
    Release(d);
}

}}
