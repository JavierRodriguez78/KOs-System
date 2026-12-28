// The 3D device for isolated programs: KOS_SC_G3D_* (libgfx3d/g3d_user.h,
// kernel/docs/user_syscall_abi.md).
//
// The device (drivers/gpu/gfx3d_device.cpp) trusts its arguments, because
// libgfx3d checked them. Here that library runs in Ring 3, so nothing it
// says counts: every descriptor is copied and every number and address in it
// is checked before the device sees it. Vertices, indices and texels are read
// in place: this is the program's only thread, so they cannot change or go
// away before the call returns. No GPU command or address comes from the
// program.

#include <lib/user_gfx3d.hpp>
#include <kos/user_media.h>
#include <memory/uaccess.hpp>
#include <drivers/gpu/gfx3d_device.hpp>
#include <g3d_device.h>
#include <g3d_user.h>

namespace kos::lib {
namespace {
namespace u = memory::uaccess;
namespace dev = drivers::gpu::gfx3d_device;
using kos::common::int32_t;
using kos::common::uint32_t;

int32_t Result(int32_t r) {
    switch (r) {
        case KOS_GFX_E_DEVICE_LOST: return KOS_SC_E_IO;
        case KOS_GFX_E_INVALID: return KOS_SC_E_ARGUMENT;
        case KOS_GFX_E_UNAVAILABLE: return KOS_SC_E_UNAVAILABLE;
        case KOS_GFX_E_NO_MEMORY: return KOS_SC_E_MEMORY;
        case KOS_GFX_E_LIMIT: return KOS_SC_E_CAPACITY;
        case KOS_GFX_E_HANDLE: return KOS_SC_E_HANDLE;
        case KOS_GFX_E_UNSUPPORTED: return KOS_SC_E_UNSUPPORTED;
        default: return r;      // done, or KOS_SC_E_AGAIN
    }
}

template<class T> bool Read(T& dst, uint32_t address) {
    return u::CopyFromUser(&dst, sizeof(dst), address, sizeof(dst)) == u::Result::Ok;
}
bool Readable(const void* p, uint32_t bytes) { return u::CheckSpan((uint32_t)p, bytes, false) == u::Result::Ok; }
bool PowerOfTwo(uint32_t n) { return n && n <= KOS_G3D_MAX_TEXTURE && !(n & (n - 1)); }

int32_t Query(uint32_t out) {
    g3d_device_status_t st{};
    dev::Get()->query(&st);
    if (st.max_size > KOS_USER_G3D_MAX_WIDTH) st.max_size = KOS_USER_G3D_MAX_WIDTH; // width ceiling; Open also checks height
    return u::CopyToUser(out, &st, sizeof(st), sizeof(st)) == u::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
}

int32_t Open(uint32_t address) {
    g3d_user_open_t o;
    if (!Read(o, address)) return KOS_SC_E_ADDRESS;
    const kos_g3d_target_t& t = o.target;
    if (o.struct_size != sizeof(o) || (o.flags & ~G3D_OPEN_DEPTH) || !t.width || !t.height ||
        t.width > KOS_USER_G3D_MAX_WIDTH || t.height > KOS_USER_G3D_MAX_HEIGHT || t.stride != t.width * 4u ||
        ((uint32_t)t.pixels & 3u)) return KOS_SC_E_ARGUMENT;
    if (u::CheckSpan((uint32_t)t.pixels, t.stride * t.height, true) != u::Result::Ok ||
        u::CheckWritable(address, sizeof(o)) != u::Result::Ok) return KOS_SC_E_ADDRESS;
    g3d_device_status_t st{};
    dev::Get()->query(&st);
    if (st.stage != G3D_STAGE_READY_3D || !(st.caps & KOS_G3D_CAP_PRESENT)) return KOS_SC_E_UNAVAILABLE;
    if (dev::OwnCount() >= G3D_USER_CONTEXTS) return KOS_SC_E_CAPACITY;
    const int32_t r = dev::Get()->open(&t, o.flags | G3D_OPEN_DEVICE_PIXELS, &o.handle);
    if (r != KOS_GFX_OK) return Result(r);
    return u::CopyToUser(address, &o, sizeof(o), sizeof(o)) == u::Result::Ok ? KOS_SC_OK : KOS_SC_E_ADDRESS;
}

int32_t Draw(uint32_t handle, uint32_t address) {
    g3d_user_draw_t d;
    if (!Read(d, address)) return KOS_SC_E_ADDRESS;
    const uint32_t corners = d.indices ? d.index_count : d.vertex_count;
    if (d.struct_size != sizeof(d) || (d.cull & ~(G3D_DRAW_CULL | G3D_DRAW_MODULATE)) ||
        (d.cull & G3D_DRAW_CULL) > KOS_G3D_CULL_FRONT || d.textured > 1u ||
        corners % 3u || corners > G3D_USER_MAX_CORNERS || d.vertex_count > KOS_G3D_MAX_VERTICES ||
        (!d.indices && d.index_count) || ((uint32_t)d.vertices & 3u) || ((uint32_t)d.indices & 1u))
        return KOS_SC_E_ARGUMENT;
    if (!corners) return KOS_SC_OK;
    if (!Readable(d.vertices, d.vertex_count * sizeof(kos_g3d_vertex_t)) ||
        (d.indices && !Readable(d.indices, d.index_count * sizeof(uint16_t)))) return KOS_SC_E_ADDRESS;
    for (uint32_t i = 0; i < d.index_count; ++i)
        if (d.indices[i] >= d.vertex_count) return KOS_SC_E_ARGUMENT;
    if (d.textured) {
        const kos_g3d_texture_t& t = d.texture;
        if (!PowerOfTwo(t.width) || !PowerOfTwo(t.height) || t.stride < t.width * 4u || (t.stride & 3u) ||
            t.stride > KOS_G3D_MAX_TEXTURE * 4u || ((uint32_t)t.pixels & 3u)) return KOS_SC_E_ARGUMENT;
        if (!Readable(t.pixels, t.stride * (t.height - 1u) + t.width * 4u)) return KOS_SC_E_ADDRESS;
    }
    const g3d_device_draw_t call = { &d.mvp, d.cull, d.textured ? &d.texture : nullptr, d.vertices, d.vertex_count,
                                     d.indices, d.index_count };
    return Result(dev::Get()->draw(handle, &call));
}
}

int32_t DispatchUserGfx3d(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    switch (op) {
        case KOS_SC_G3D_QUERY:
            return b != sizeof(g3d_device_status_t) || c ? KOS_SC_E_ARGUMENT : Query(a);
        case KOS_SC_G3D_OPEN:
            return b != sizeof(g3d_user_open_t) || c ? KOS_SC_E_ARGUMENT : Open(a);
        default: break;
    }
    // The rest name a context. One that is not the caller's reads as lost
    const auto state = dev::OwnState(a);
    if (state == dev::Own::None) return KOS_SC_E_IO;
    if (op == KOS_SC_G3D_CLOSE) {
        if (b || c) return KOS_SC_E_ARGUMENT;
        dev::Get()->close(a);
        return KOS_SC_OK;
    }
    if (state == dev::Own::Lost) return KOS_SC_E_IO;        // only to be closed
    switch (op) {
        case KOS_SC_G3D_CLEAR:
            if ((b & ~(KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH))) return KOS_SC_E_ARGUMENT;
            return Result(dev::Get()->clear(a, b, c & 0x00FFFFFFu));
        case KOS_SC_G3D_DRAW:
            return c != sizeof(g3d_user_draw_t) ? KOS_SC_E_ARGUMENT : Draw(a, b);
        case KOS_SC_G3D_PRESENT:
            return c ? KOS_SC_E_ARGUMENT : Result(dev::PresentUser(a, b));
        default:
            return KOS_SC_E_OPERATION;
    }
}
}
