// virtio-gpu as libgfx3d's device (#51): see include/drivers/gpu/gfx3d_device.hpp.
//
// Programs call these functions directly, in their own thread and address
// space (as every system call today), so their buffers are read and written
// in place. The 3D lock, with interrupts off, is held for the device's steps
// only, not while pixels are copied.

#include <drivers/gpu/gfx3d_device.hpp>
#include <drivers/gpu/virgl_gfx3d.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <drivers/gpu/virtio_display.hpp>
#include <ui/app_gfx.hpp>
#include <process/scheduler.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>
#include <memory/uaccess.hpp>
#include <kos/user_syscall.h>
#include <g3d_device.h>

// For the kernel's copy of libgfx3d (kcc programs): its own is weak
extern "C" int32_t kos_gfx_present(kos_gfx_window_t window, const kos_gfx_surface_t* surface) {
    return kos::ui::appgfx::Present(window, surface);
}

namespace kos { namespace drivers { namespace gpu { namespace gfx3d_device {

namespace {

using namespace kos::drivers::gpu::virtio_gpu;
using kos::console::Logger;

Gfx3dTable g_table;
gfx3d_device::Frames g_frames = { 0, 0, 0 };
using Route = virtio_gpu::Frames;

uint32_t Thread() { return kos::process::SchedulerAPI::GetCurrentThreadId(); }
uint32_t Space() {
    auto* sch = kos::process::g_scheduler;
    auto* t = sch ? sch->GetCurrentTask() : nullptr;
    return t ? t->page_dir : 0;
}

void Query(g3d_device_status_t* out) {
    *out = g3d_device_status_t{};
    const Info& i = VirtioGpuDriver::GetInfo();
    if (i.stage == Stage::Absent) return;               // G3D_STAGE_ABSENT
    kos::sys::snprintf(out->name, sizeof out->name, "%s",
                       i.three_d == Virgl3d::Ready ? "virtio-gpu (virgl)" : "virtio-gpu");
    if (VirtioGpuDriver::ReadyScene()) {
        out->stage = G3D_STAGE_READY_3D;
        out->caps = KOS_G3D_CAPS_REQUIRED | KOS_G3D_CAP_PRESENT | KOS_G3D_CAP_MODULATE |
                    (virtio_display::Active() ? KOS_G3D_CAP_NO_COPY : 0u);
        const uint32_t side = VirtioGpuDriver::GetVirgl().caps.max_texture_2d_size;
        out->max_size = side && side < KOS_G3D_MAX_SIZE ? side : KOS_G3D_MAX_SIZE;
    } else if (i.stage == Stage::Ready && i.three_d == Virgl3d::NoVirglFeature) {
        out->stage = G3D_STAGE_DISPLAY_ONLY;
    } else {
        out->stage = i.stage == Stage::Found ? G3D_STAGE_FOUND : G3D_STAGE_FAILED;
    }
}

// The first failure of a context: libgfx3d then closes it. The program hears
// "device lost", the log says what it was
int32_t Failed(const char* what, const Gfx3dContext* c) {
    char line[120];
    kos::sys::snprintf(line, sizeof line, "gfx3d: %s failed, thread %u loses its 3D device: %s", what, Thread(),
                       c ? Gpu3dResultName(c->Failure()) : "no such context");
    Logger::Log(line);
    return KOS_GFX_E_DEVICE_LOST;
}

struct OpenArgs { const kos_g3d_target_t* target; uint32_t flags, space, thread, handle; Route route; };
Gpu3dResult OpenStep(Gpu3d& g, void* a) {
    OpenArgs& o = *(OpenArgs*)a;
    const uint32_t desktop = virtio_display::ContextLocked();
    o.route = !(o.flags & G3D_OPEN_DEVICE_PIXELS) ? Route::Program : desktop ? Route::OnDevice : Route::Copied;
    return g_table.Open(g, *o.target, (o.flags & G3D_OPEN_DEPTH) != 0, o.space, o.thread, &o.handle, o.route, desktop);
}

int32_t Open(const kos_g3d_target_t* target, uint32_t flags, uint32_t* handle) {
    Service();                          // killed programs may hold the last ones
    OpenArgs o = { target, flags, Space(), Thread(), 0, Route::Program };
    const Gpu3dResult r = VirtioGpuDriver::With3d(OpenStep, &o);
    *handle = o.handle;
    char line[160];
    kos::sys::snprintf(line, sizeof line, "gfx3d: thread %u, %ux%u%s: %s%s", o.thread, target->width, target->height,
                       (flags & G3D_OPEN_DEPTH) ? " with depth" : "",
                       r == Gpu3dResult::Ok ? "virtio-gpu (virgl) draws, " : "no 3D context: ",
                       r != Gpu3dResult::Ok ? Gpu3dResultName(r)
                       : o.route == Route::OnDevice ? "the desktop shows its frames without a copy"
                       : o.route == Route::Copied ? "each frame is read back (diagnostic copy)"
                       : "each draw is read back (diagnostic copy)");
    Logger::Log(line);
    return r == Gpu3dResult::Ok ? KOS_GFX_OK : KOS_GFX_E_NO_MEMORY;
}

struct CloseArgs { uint32_t handle, space, thread; };
void Close(uint32_t handle) {
    CloseArgs c = { handle, Space(), 0 };
    VirtioGpuDriver::With3d([](Gpu3d& g, void* a) {
        g_table.Close(g, ((CloseArgs*)a)->handle, ((CloseArgs*)a)->space);
        return Gpu3dResult::Ok;
    }, &c);
    virtio_display::SurfaceChanged();       // if a window still shows it: black
}

struct Work { Gfx3dContext* context; uint32_t flags, color; const SceneDraw* draw; };

int32_t Clear(uint32_t handle, uint32_t flags, uint32_t color) {
    // Only its own program closes it, so it stays after the lookup
    Work w = { g_table.Find(handle, Space()), flags, color, nullptr };
    if (!w.context) return Failed("clear", nullptr);
    const Gpu3dResult r = VirtioGpuDriver::With3d([](Gpu3d& g, void* a) {
        const Work& k = *(Work*)a;
        return k.context->Clear(g, k.flags, k.color);
    }, &w);
    if (r != Gpu3dResult::Ok) return Failed("clear", w.context);
    w.context->Cleared(flags, color);
    return KOS_GFX_OK;
}

int32_t Draw(uint32_t handle, const g3d_device_draw_t* d) {
    if ((d->indices ? d->index_count : d->vertex_count) == 0) return KOS_GFX_OK;
    const SceneDraw s = { d->mvp, d->cull & G3D_DRAW_CULL, d->texture, d->vertices, d->vertex_count, d->indices,
                          d->index_count, (d->cull & G3D_DRAW_MODULATE) != 0 };
    Work w = { g_table.Find(handle, Space()), 0, 0, &s };
    if (!w.context) return Failed("draw", nullptr);
    w.context->TakePixels();
    Gpu3dResult r = VirtioGpuDriver::With3d([](Gpu3d& g, void* a) {
        return ((Work*)a)->context->Draw(g, *((Work*)a)->draw);
    }, &w);
    if (r == Gpu3dResult::Ok && w.context->Where() != Route::Program) return KOS_GFX_OK;
    if (r == Gpu3dResult::Ok)
        r = VirtioGpuDriver::With3d([](Gpu3d& g, void* a) { return ((Work*)a)->context->ReadBack(g); }, &w);
    if (r != Gpu3dResult::Ok) return Failed("draw", w.context);
    w.context->GivePixels();
    ++g_frames.read_back;
    return KOS_GFX_OK;
}

int32_t Present(uint32_t handle, kos_gfx_window_t window) {
    Work w = { g_table.Find(handle, Space()), 0, 0, nullptr };
    if (!w.context) return Failed("present", nullptr);
    const kos_g3d_target_t& t = w.context->Target();
    // Before the frame is given up: a bad window changes nothing
    const int32_t bad = kos::ui::appgfx::CheckWindow(window, t.width, t.height);
    if (bad != KOS_GFX_OK) return bad;
    const bool direct = w.context->Where() == Route::OnDevice;
    const Gpu3dResult r = direct
        ? VirtioGpuDriver::With3d([](Gpu3d& g, void* a) { return ((Work*)a)->context->Swap(g); }, &w)
        : VirtioGpuDriver::With3d([](Gpu3d& g, void* a) { return ((Work*)a)->context->ReadBack(g); }, &w);
    if (r != Gpu3dResult::Ok) return Failed("present", w.context);
    if (direct) {
        ++g_frames.on_device;
        return kos::ui::appgfx::PresentSurface(window, handle, t.width, t.height);
    }
    w.context->GivePixels();
    ++g_frames.copied;
    const kos_gfx_surface_t s = { sizeof s, KOS_GFX_FORMAT_XRGB8888, t.width, t.height, t.stride,
                                  t.stride * (t.height - 1u) + t.width * 4u, t.pixels };
    return kos::ui::appgfx::Present(window, &s);
}

const g3d_device_t g_device = { G3D_DEVICE_INTERFACE, Query, Open, Close, Clear, Draw, Present };

} // namespace

const g3d_device* Get() { return &g_device; }

uint32_t OwnCount() { return g_table.CountSpace(Space()); }
Own OwnState(uint32_t handle) {
    const Gfx3dContext* c = g_table.Find(handle, Space());
    return !c ? Own::None : c->Failure() == Gpu3dResult::Ok ? Own::Ok : Own::Lost;
}

int32_t PresentUser(uint32_t handle, uint32_t window) {
    namespace u = kos::memory::uaccess;
    Work w = { g_table.Find(handle, Space()), 0, 0, nullptr };
    if (!w.context) return KOS_GFX_E_DEVICE_LOST;
    const kos_g3d_target_t& t = w.context->Target();
    // Everything that can be refused comes before the frame is given up, so
    // a program told to try again presents the same one
    const int32_t bad = kos::ui::appgfx::CheckWindow(window, t.width, t.height);
    if (bad != KOS_GFX_OK) return bad;
    if (kos::ui::appgfx::WindowPending(window)) return KOS_SC_E_AGAIN;
    if (w.context->Where() == Route::OnDevice) {
        if (VirtioGpuDriver::With3d([](Gpu3d& g, void* a) { return ((Work*)a)->context->Swap(g); }, &w) != Gpu3dResult::Ok)
            return Failed("present", w.context);
        ++g_frames.on_device;
        return kos::ui::appgfx::PresentSurface(window, handle, t.width, t.height);
    }
    if (u::CheckSpan((uint32_t)t.pixels, t.stride * (t.height - 1u) + t.width * 4u, true) != u::Result::Ok)
        return KOS_GFX_E_INVALID;
    if (VirtioGpuDriver::With3d([](Gpu3d& g, void* a) { return ((Work*)a)->context->ReadBack(g); }, &w) != Gpu3dResult::Ok)
        return Failed("present", w.context);
    w.context->GivePixels();
    ++g_frames.copied;
    return 1;
}

uint32_t FrontLocked(uint32_t handle) { return g_table.Front(handle); }

Frames GetFrames() { return g_frames; }

void DescribeSelection(void (*sink)(void*, const char*), void* ctx) {
    g3d_device_status_t st{};
    Query(&st);
    const kos_g3d_target_t probe = { nullptr, 1, 1, 4 };
    uint32_t auto_reason = 0, software_reason = 0, hardware_reason = 0;
    const auto automatic = g3d_select(KOS_G3D_MODE_AUTO, &st, G3D_DEVICE_INTERFACE, &probe, &auto_reason);
    const auto software = g3d_select(KOS_G3D_MODE_SOFTWARE, &st, G3D_DEVICE_INTERFACE, &probe, &software_reason);
    const auto hardware = g3d_select(KOS_G3D_MODE_HARDWARE, &st, G3D_DEVICE_INTERFACE, &probe, &hardware_reason);
    const auto name = [](uint32_t selected) {
        return selected == KOS_G3D_BACKEND_DEVICE ? "VirGL" :
               selected == KOS_G3D_BACKEND_CPU ? "CPU" : "unavailable";
    };
    char line[180];
    kos::sys::snprintf(line, sizeof line, "gpuinfo: gfx3d probe=1x1 auto=%s software=%s hardware=%s",
                       name(automatic), name(software), name(hardware));
    sink(ctx, line);
    kos::sys::snprintf(line, sizeof line, "gpuinfo: gfx3d auto reason=%s; device=%s max_side=%u caps=%x",
                       kos_g3d_reason_text(auto_reason), st.name[0] ? st.name : "none",
                       st.max_size, st.caps);
    sink(ctx, line);
}

void Install() {
    g3d_set_device(&g_device);
    g3d_device_status_t st;
    Query(&st);
    const kos_g3d_target_t any = { nullptr, 1, 1, 4 };
    uint32_t reason = 0;
    const uint32_t b = g3d_select(KOS_G3D_MODE_AUTO, &st, G3D_DEVICE_INTERFACE, &any, &reason);
    char line[120];
    kos::sys::snprintf(line, sizeof line, "%s (auto: %s)%s%s", b == KOS_G3D_BACKEND_DEVICE ? "3D device" : "CPU",
                       kos_g3d_reason_text(reason), st.name[0] ? ", device " : "", st.name);
    Logger::LogKV("gfx3d: programs draw with", line);
}

void ProcessExit(uint32_t space) {
    if (!g_table.Count()) return;
    CloseArgs c = { 0, space, 0 };
    VirtioGpuDriver::With3d([](Gpu3d& g, void* a) {
        g_table.CloseSpace(g, ((CloseArgs*)a)->space);
        return Gpu3dResult::Ok;
    }, &c);
    virtio_display::SurfaceChanged();
}

void Service() {
    auto* sch = kos::process::g_scheduler;
    if (!sch) return;
    for (uint32_t i = 0; i < Gfx3dTable::kMax; ++i) {
        const uint32_t thread = g_table.Thread(i);
        if (!thread || sch->IsAlive(thread)) continue;
        CloseArgs c = { 0, 0, thread };
        VirtioGpuDriver::With3d([](Gpu3d& g, void* a) {
            g_table.CloseThread(g, ((CloseArgs*)a)->thread);
            return Gpu3dResult::Ok;
        }, &c);
        virtio_display::SurfaceChanged();
    }
}

}}}} // namespace kos::drivers::gpu::gfx3d_device
