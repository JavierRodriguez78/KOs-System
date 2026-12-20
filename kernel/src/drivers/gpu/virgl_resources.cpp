// VirGL 3D contexts, resources, transfers and fences (#47). See
// include/drivers/gpu/virgl_resources.hpp and kernel/docs/virtio_gpu.md.

#include <drivers/gpu/virgl_resources.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

namespace {

constexpr uint32_t kPage = 4096;

enum : uint8_t { kFree = 0, kAlive = 1, kStuck = 2 };

void Zero(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    for (uint32_t i = 0; i < n; ++i) b[i] = 0;
}

bool IsBuffer(ResourceKind k) { return k == ResourceKind::Vertex || k == ResourceKind::Index; }

void Header(CtrlHeader* h, uint32_t type, uint32_t ctx) {
    h->type = type;
    h->ctx_id = ctx;
}

} // namespace

const char* ResourceKindName(ResourceKind k) {
    switch (k) {
        case ResourceKind::Vertex: return "vertex";
        case ResourceKind::Index: return "index";
        case ResourceKind::Color: return "color";
        case ResourceKind::Depth: return "depth";
        case ResourceKind::Scanout: return "scanout";
        case ResourceKind::Float: return "float";
        case ResourceKind::Weights: return "weights";
    }
    return "?";
}

const char* Gpu3dResultName(Gpu3dResult r) {
    switch (r) {
        case Gpu3dResult::Ok: return "ok";
        case Gpu3dResult::NotReady: return "no 3D device";
        case Gpu3dResult::Lost: return "the device was lost";
        case Gpu3dResult::BadContext: return "not an open context";
        case Gpu3dResult::BadResource: return "not a resource of the context";
        case Gpu3dResult::BadArgs: return "bad size or region";
        case Gpu3dResult::TooMany: return "too many contexts, resources or fences";
        case Gpu3dResult::NoMemory: return "no memory for the backing";
        case Gpu3dResult::Fragmented: return "the backing is too fragmented";
        case Gpu3dResult::Refused: return "the device refused a command";
        case Gpu3dResult::BadFence: return "a fence was not signalled";
        case Gpu3dResult::Mismatch: return "the data read back differs";
        case Gpu3dResult::Pending: return "not finished yet";
        case Gpu3dResult::Busy: return "earlier work is not finished";
        case Gpu3dResult::Late: return "past its deadline";
    }
    return "?";
}

void Gpu3d::Init(CommandPort* port, DmaMemory* mem, uint32_t max_texture) {
    port_ = (port && mem) ? port : nullptr;
    mem_ = mem;
    max_texture_ = max_texture ? max_texture : kDefaultMaxTexture;
    lost_ = false;
    next_fence_ = 0;
    Zero(&stats_, sizeof stats_);
    Zero(ctx_, sizeof ctx_);
    Zero(res_, sizeof res_);
}

Gpu3d::Context* Gpu3d::Ctx(uint32_t id) {
    if (id == 0 || id > kMaxContexts || !ctx_[id - 1].open) return nullptr;
    return &ctx_[id - 1];
}

Gpu3d::Resource* Gpu3d::Res(uint32_t ctx, uint32_t id) {
    if (id == 0 || id > kMaxResources) return nullptr;
    Resource& r = res_[id - 1];
    return (r.state == kAlive && r.ctx == ctx) ? &r : nullptr;
}

uint32_t Gpu3d::Send(const void* cmd, uint32_t len, void* resp, uint32_t resp_len) {
    const uint32_t t = port_->Command(cmd, len, resp, resp_len, nullptr);
    if (t == 0) {
        stats_.last_command = ((const CtrlHeader*)cmd)->type;
        stats_.last_response = 0;
        LoseAll();
    }
    return t;
}

uint32_t Gpu3d::SendFenced(void* cmd, uint32_t len, Gpu3dResult* bad) {
    *bad = Gpu3dResult::Ok;
    if (next_fence_ >= kLastFenceId) { *bad = Gpu3dResult::TooMany; return 0; }
    CtrlHeader* h = (CtrlHeader*)cmd;
    h->flags |= FLAG_FENCE;
    h->fence_id = ++next_fence_;
    CtrlHeader r;
    Zero(&r, sizeof r);
    const uint32_t t = Send(cmd, len, &r, sizeof r);
    if (t == resp::OK_NODATA) {
        if (!(r.flags & FLAG_FENCE) || r.fence_id != h->fence_id) {
            stats_.last_command = h->type;
            stats_.last_response = t;
            *bad = Gpu3dResult::BadFence;
        } else {
            stats_.last_fence = r.fence_id;
            ++stats_.fences;
        }
    }
    return t;
}

Gpu3dResult Gpu3d::Post(void* cmd, uint32_t len, bool fenced, Ticket* ticket) {
    CtrlHeader* h = (CtrlHeader*)cmd;
    if (fenced) {
        if (next_fence_ >= kLastFenceId) return Gpu3dResult::TooMany;
        h->flags |= FLAG_FENCE;
        h->fence_id = next_fence_ + 1;
    }
    const uint32_t id = port_->Post(cmd, len);
    if (id == CommandPort::kNoRoom) return Gpu3dResult::TooMany;
    if (id == CommandPort::kNoDevice) {
        LoseAll();
        return Refused(h->type, 0);
    }
    if (fenced) ++next_fence_;
    *ticket = { id, h->type, fenced ? h->fence_id : 0 };
    return Gpu3dResult::Ok;
}

Gpu3dResult Gpu3d::Check(Ticket* t) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!t->id) return Gpu3dResult::BadArgs;
    CtrlHeader r;
    Zero(&r, sizeof r);
    const uint32_t answer = port_->Poll(t->id, &r, sizeof r);
    if (answer == CommandPort::kPending) return Gpu3dResult::Pending;
    const Ticket was = *t;
    *t = Ticket{};
    if (answer == 0) LoseAll();
    if (answer != resp::OK_NODATA) return Refused(was.type, answer);
    if (was.fence) {
        if (!(r.flags & FLAG_FENCE) || r.fence_id != was.fence) {
            stats_.last_command = was.type;
            stats_.last_response = answer;
            return Gpu3dResult::BadFence;
        }
        if (was.fence > stats_.last_fence) stats_.last_fence = was.fence;
        ++stats_.fences;
    }
    if (was.type != cmd::SUBMIT_3D) ++stats_.transfers;
    return Gpu3dResult::Ok;
}

void Gpu3d::Forget(Ticket* t) {
    if (port_ && t->id) port_->Forget(t->id);
    *t = Ticket{};
}

Gpu3dResult Gpu3d::Refused(uint32_t command, uint32_t response) {
    stats_.last_command = command;
    stats_.last_response = response;
    return response == 0 ? Gpu3dResult::Lost : Gpu3dResult::Refused;
}

// The device was reset: it holds nothing any more. Memory it was given is
// abandoned, as the driver's own DMA pages are, in case it ignored the reset.
void Gpu3d::LoseAll() {
    lost_ = true;
    for (Resource& r : res_) {
        if (r.mem) stats_.abandoned_bytes += r.alloc;
        r = Resource{};
    }
    for (Context& c : ctx_) c.resources = 0;
    stats_.resources = 0;
    stats_.bytes = 0;
    stats_.device_bytes = 0;
}

void Gpu3d::Release(Resource& r, bool free_memory) {
    if (r.mem) {
        if (free_memory && !r.keep) mem_->Free(r.mem, r.alloc);
        else stats_.abandoned_bytes += r.alloc;
    }
    if (r.state == kAlive) {
        if (r.ctx && r.ctx <= kMaxContexts && ctx_[r.ctx - 1].resources) --ctx_[r.ctx - 1].resources;
        --stats_.resources;
        stats_.bytes -= r.alloc;
        stats_.device_bytes -= r.device;
    }
    r = Resource{};
}

Gpu3dResult Gpu3d::OpenContext(const char* name, uint32_t* ctx) {
    if (!ctx) return Gpu3dResult::BadArgs;
    *ctx = 0;
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    uint32_t id = 0;
    for (uint32_t i = 0; i < kMaxContexts && !id; ++i) if (!ctx_[i].open) id = i + 1;
    if (!id) return Gpu3dResult::TooMany;
    CtxCreate c;
    Zero(&c, sizeof c);
    Header(&c.hdr, cmd::CTX_CREATE, id);
    uint32_t n = 0;
    if (name) for (; name[n] && n + 1 < sizeof c.debug_name; ++n) c.debug_name[n] = name[n];
    c.nlen = n;
    CtrlHeader r;
    Zero(&r, sizeof r);
    const uint32_t t = Send(&c, sizeof c, &r, sizeof r);
    if (t != resp::OK_NODATA) return Refused(cmd::CTX_CREATE, t);
    ctx_[id - 1].open = true;
    ctx_[id - 1].resources = 0;
    ++stats_.contexts;
    *ctx = id;
    return Gpu3dResult::Ok;
}

Gpu3dResult Gpu3d::CloseContext(uint32_t ctx) {
    Context* c = Ctx(ctx);
    if (!c) return Gpu3dResult::BadContext;
    Gpu3dResult result = Gpu3dResult::Ok;
    for (uint32_t i = 0; i < kMaxResources && !lost_; ++i) {
        if (res_[i].state != kAlive || res_[i].ctx != ctx) continue;
        const Gpu3dResult r = DestroyResource(ctx, i + 1);
        if (r != Gpu3dResult::Ok && result == Gpu3dResult::Ok) result = r;
    }
    if (!lost_) {
        CtxDestroy d;
        Zero(&d, sizeof d);
        Header(&d.hdr, cmd::CTX_DESTROY, ctx);
        CtrlHeader r;
        Zero(&r, sizeof r);
        const uint32_t t = Send(&d, sizeof d, &r, sizeof r);
        if (t != resp::OK_NODATA && result == Gpu3dResult::Ok) result = Refused(cmd::CTX_DESTROY, t);
    }
    if (lost_) result = Gpu3dResult::Lost;
    c->open = false;
    c->resources = 0;
    --stats_.contexts;
    return result;
}

Gpu3dResult Gpu3d::BuildBacking(uint32_t ctx, uint32_t id, uint8_t* mem, uint32_t size, uint32_t* len) {
    ResourceAttachBacking* ab = (ResourceAttachBacking*)cmd_;
    MemEntry* e = (MemEntry*)(cmd_ + sizeof *ab);
    Zero(cmd_, sizeof cmd_);
    uint32_t n = 0;
    for (uint32_t off = 0; off < size; off += kPage) {
        const uint64_t phys = mem_->PagePhys(mem + off);
        if (!phys) return Gpu3dResult::NoMemory;
        // The device sees the bytes in use only, not the last page's rest
        const uint32_t part = size - off < kPage ? size - off : kPage;
        if (n && e[n - 1].addr + e[n - 1].length == phys) { e[n - 1].length += part; continue; }
        if (n == kMaxBackingRanges) return Gpu3dResult::Fragmented;
        e[n].addr = phys;
        e[n].length = part;
        ++n;
    }
    Header(&ab->hdr, cmd::RESOURCE_ATTACH_BACKING, ctx);
    ab->resource_id = id;
    ab->nr_entries = n;
    *len = (uint32_t)(sizeof *ab + n * sizeof(MemEntry));
    return Gpu3dResult::Ok;
}

Gpu3dResult Gpu3d::Stage(uint32_t ctx, uint32_t res, uint32_t from) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx)) return Gpu3dResult::BadContext;
    Resource* rs = Res(ctx, res);
    const Resource* lender = Res(ctx, from);
    if (!rs || rs->kind != ResourceKind::Weights || !lender || !lender->mem) return Gpu3dResult::BadResource;
    if (rs->stage || lender->size < rs->stride) return Gpu3dResult::BadArgs;
    uint32_t len = 0;
    const Gpu3dResult b = BuildBacking(ctx, res, lender->mem, lender->size, &len);
    if (b != Gpu3dResult::Ok) return b;
    CtrlHeader r;
    Zero(&r, sizeof r);
    const uint32_t t = Send(cmd_, len, &r, sizeof r);
    if (t != resp::OK_NODATA) return Refused(cmd::RESOURCE_ATTACH_BACKING, t);
    rs->stage = from;
    return Gpu3dResult::Ok;
}

Gpu3dResult Gpu3d::Unstage(uint32_t ctx, uint32_t res) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx)) return Gpu3dResult::BadContext;
    Resource* rs = Res(ctx, res);
    if (!rs || !rs->stage) return Gpu3dResult::BadResource;
    ResourceUnref u;            // DETACH_BACKING has the same layout
    Zero(&u, sizeof u);
    Header(&u.hdr, cmd::RESOURCE_DETACH_BACKING, ctx);
    u.resource_id = res;
    CtrlHeader r;
    Zero(&r, sizeof r);
    const uint32_t t = Send(&u, sizeof u, &r, sizeof r);
    if (t == resp::OK_NODATA) { rs->stage = 0; return Gpu3dResult::Ok; }
    return Refused(cmd::RESOURCE_DETACH_BACKING, t);        // still lent
}

Gpu3dResult Gpu3d::CreateResource(uint32_t ctx, ResourceKind kind, uint32_t width, uint32_t height,
                                  uint32_t* res) {
    if (!res) return Gpu3dResult::BadArgs;
    *res = 0;
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    Context* c = Ctx(ctx);
    if (!c) return Gpu3dResult::BadContext;

    // What it is and how big
    uint32_t target = virgl_hw::TARGET_TEXTURE_2D, format = 0, bind = 0, stride = 0, flags = 0;
    uint64_t size = 0;
    switch (kind) {
        case ResourceKind::Vertex: bind = virgl_hw::BIND_VERTEX_BUFFER; break;
        case ResourceKind::Index: bind = virgl_hw::BIND_INDEX_BUFFER; break;
        case ResourceKind::Color:
            format = virgl_hw::FORMAT_B8G8R8A8_UNORM;
            bind = virgl_hw::BIND_RENDER_TARGET | virgl_hw::BIND_SAMPLER_VIEW;
            break;
        case ResourceKind::Depth:
            format = virgl_hw::FORMAT_S8_UINT_Z24_UNORM;
            bind = virgl_hw::BIND_DEPTH_STENCIL;
            break;
        case ResourceKind::Scanout:
            format = virgl_hw::FORMAT_B8G8R8A8_UNORM;
            bind = virgl_hw::BIND_RENDER_TARGET;
            flags = virgl_hw::RESOURCE_Y_0_TOP;
            break;
        case ResourceKind::Float:
        case ResourceKind::Weights:
            format = virgl_hw::FORMAT_R32G32B32A32_FLOAT;
            bind = virgl_hw::BIND_RENDER_TARGET | virgl_hw::BIND_SAMPLER_VIEW;
            break;
        default: return Gpu3dResult::BadArgs;
    }
    const bool weights = kind == ResourceKind::Weights;
    const bool backed = kind != ResourceKind::Scanout && !weights;
    if (width == 0 || height == 0) return Gpu3dResult::BadArgs;
    if (IsBuffer(kind)) {
        if (height != 1) return Gpu3dResult::BadArgs;
        target = virgl_hw::TARGET_BUFFER;
        format = virgl_hw::FORMAT_R8_UNORM;
        size = width;
    } else {
        if (width > max_texture_ || height > max_texture_) return Gpu3dResult::BadArgs;
        stride = width * (kind == ResourceKind::Float || weights ? 16 : 4);
        size = (uint64_t)stride * height;
    }
    if (size > (weights ? kMaxWeightsBytes : kMaxResourceBytes)) return Gpu3dResult::BadArgs;
    const uint32_t device = (uint32_t)size;
    if (weights && (stats_.device_bytes > kMaxDeviceBytes || device > kMaxDeviceBytes - stats_.device_bytes))
        return Gpu3dResult::NoMemory;
    if (!backed) size = 0;
    if (kind == ResourceKind::Scanout) stride = 0;
    if (c->resources >= kMaxResourcesPerContext) return Gpu3dResult::TooMany;
    const uint32_t alloc = ((uint32_t)size + kPage - 1) & ~(kPage - 1);
    if (stats_.bytes + alloc > kMaxTotalBytes) return Gpu3dResult::NoMemory;
    uint32_t id = 0;
    for (uint32_t i = 0; i < kMaxResources && !id; ++i) if (res_[i].state == kFree) id = i + 1;
    if (!id) return Gpu3dResult::TooMany;

    // Its guest backing, as physical ranges (adjacent pages merged)
    uint8_t* mem = backed ? (uint8_t*)mem_->Alloc(alloc) : nullptr;
    if (backed && !mem) return Gpu3dResult::NoMemory;
    Zero(mem, alloc);
    uint32_t len = 0;
    if (backed) {
        const Gpu3dResult b = BuildBacking(ctx, id, mem, (uint32_t)size, &len);
        if (b != Gpu3dResult::Ok) { mem_->Free(mem, alloc); return b; }
    }

    // 1. The resource
    ResourceCreate3d cr;
    Zero(&cr, sizeof cr);
    Header(&cr.hdr, cmd::RESOURCE_CREATE_3D, ctx);
    cr.resource_id = id;
    cr.target = target;
    cr.format = format;
    cr.bind = bind;
    cr.width = width;
    cr.height = height;
    cr.depth = 1;
    cr.array_size = 1;
    cr.flags = flags;
    CtrlHeader r;
    Zero(&r, sizeof r);
    uint32_t t = Send(&cr, sizeof cr, &r, sizeof r);
    if (t != resp::OK_NODATA) {
        if (mem) mem_->Free(mem, alloc);        // the device never saw it
        return Refused(cmd::RESOURCE_CREATE_3D, t);
    }
    Resource& rs = res_[id - 1];
    rs.state = kAlive;
    rs.kind = kind;
    rs.ctx = ctx;
    rs.width = width;
    rs.height = height;
    rs.stride = stride;
    rs.size = (uint32_t)size;
    rs.alloc = alloc;
    rs.mem = mem;
    rs.device = device;
    ++c->resources;
    ++stats_.resources;
    stats_.bytes += alloc;
    stats_.device_bytes += device;

    // 2. Its backing, 3. in the context. A refusal undoes the resource
    if (backed) t = Send(cmd_, len, &r, sizeof r);
    uint32_t failed = cmd::RESOURCE_ATTACH_BACKING;
    if (t == resp::OK_NODATA) {
        CtxResource a;
        Zero(&a, sizeof a);
        Header(&a.hdr, cmd::CTX_ATTACH_RESOURCE, ctx);
        a.resource_id = id;
        t = Send(&a, sizeof a, &r, sizeof r);
        failed = cmd::CTX_ATTACH_RESOURCE;
    }
    if (t != resp::OK_NODATA) {
        if (t == 0) return Refused(failed, 0);      // lost: already dropped
        const Gpu3dResult why = Refused(failed, t);
        ResourceUnref u;
        Zero(&u, sizeof u);
        Header(&u.hdr, cmd::RESOURCE_UNREF, ctx);
        u.resource_id = id;
        const uint32_t ut = Send(&u, sizeof u, &r, sizeof r);
        if (ut == resp::OK_NODATA) Release(rs, true);
        else if (ut != 0) {
            // It keeps the id; the backing too, unless it refused to take it
            Release(rs, failed == cmd::RESOURCE_ATTACH_BACKING);
            rs.state = kStuck;
            ++stats_.stuck;
        }
        return why;
    }
    ++stats_.created;
    *res = id;
    return Gpu3dResult::Ok;
}

Gpu3dResult Gpu3d::DestroyResource(uint32_t ctx, uint32_t res) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx)) return Gpu3dResult::BadContext;
    Resource* rs = Res(ctx, res);
    if (!rs) return Gpu3dResult::BadResource;
    Gpu3dResult result = Gpu3dResult::Ok;
    // Memory it lends comes back first. If the device refuses, it stays lent
    // and is not freed
    for (uint32_t i = 0; i < kMaxResources; ++i) {
        if (res_[i].state != kAlive || res_[i].stage != res) continue;
        result = Unstage(ctx, i + 1);
        if (result == Gpu3dResult::Lost) return result;
        if (result != Gpu3dResult::Ok) { rs->keep = true; res_[i].stage = 0; }
    }
    CtxResource d;
    Zero(&d, sizeof d);
    Header(&d.hdr, cmd::CTX_DETACH_RESOURCE, ctx);
    d.resource_id = res;
    CtrlHeader r;
    Zero(&r, sizeof r);
    uint32_t t = Send(&d, sizeof d, &r, sizeof r);
    if (t == 0) return Refused(cmd::CTX_DETACH_RESOURCE, 0);
    if (t != resp::OK_NODATA) result = Refused(cmd::CTX_DETACH_RESOURCE, t);
    // RESOURCE_UNREF also takes the backing back (and the resource out of any context)
    ResourceUnref u;
    Zero(&u, sizeof u);
    Header(&u.hdr, cmd::RESOURCE_UNREF, ctx);
    u.resource_id = res;
    t = Send(&u, sizeof u, &r, sizeof r);
    if (t == 0) return Refused(cmd::RESOURCE_UNREF, 0);
    if (t == resp::OK_NODATA) {
        Release(*rs, true);
        ++stats_.destroyed;
        return result;
    }
    if (rs->stage) res_[rs->stage - 1].keep = true;
    Release(*rs, false);                // the device may still hold the backing
    rs->state = kStuck;
    ++stats_.stuck;
    return Refused(cmd::RESOURCE_UNREF, t);
}

Gpu3dResult Gpu3d::Share(uint32_t ctx, uint32_t res, uint32_t with) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx) || !Ctx(with) || ctx == with) return Gpu3dResult::BadContext;
    if (!Res(ctx, res)) return Gpu3dResult::BadResource;
    CtxResource a;
    Zero(&a, sizeof a);
    Header(&a.hdr, cmd::CTX_ATTACH_RESOURCE, with);
    a.resource_id = res;
    CtrlHeader r;
    Zero(&r, sizeof r);
    const uint32_t t = Send(&a, sizeof a, &r, sizeof r);
    return t == resp::OK_NODATA ? Gpu3dResult::Ok : Refused(cmd::CTX_ATTACH_RESOURCE, t);
}

Gpu3dResult Gpu3d::SetScanout(uint32_t ctx, uint32_t res, uint32_t scanout) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx)) return Gpu3dResult::BadContext;
    const Resource* rs = Res(ctx, res);
    if (!rs || rs->kind != ResourceKind::Scanout) return Gpu3dResult::BadResource;
    if (scanout >= kMaxScanouts) return Gpu3dResult::BadArgs;
    virtio_gpu::SetScanout s;
    Zero(&s, sizeof s);
    Header(&s.hdr, cmd::SET_SCANOUT, 0);
    s.r.width = rs->width;
    s.r.height = rs->height;
    s.scanout_id = scanout;
    s.resource_id = res;
    CtrlHeader r;
    Zero(&r, sizeof r);
    const uint32_t t = Send(&s, sizeof s, &r, sizeof r);
    return t == resp::OK_NODATA ? Gpu3dResult::Ok : Refused(cmd::SET_SCANOUT, t);
}

Gpu3dResult Gpu3d::Flush(uint32_t ctx, uint32_t res, const Region* region) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx)) return Gpu3dResult::BadContext;
    const Resource* rs = Res(ctx, res);
    if (!rs || rs->kind != ResourceKind::Scanout) return Gpu3dResult::BadResource;
    Region g = { 0, 0, rs->width, rs->height };
    if (region) g = *region;
    if (g.w == 0 || g.h == 0 || g.x > rs->width || g.w > rs->width - g.x ||
        g.y > rs->height || g.h > rs->height - g.y) return Gpu3dResult::BadArgs;
    ResourceFlush f;
    Zero(&f, sizeof f);
    Header(&f.hdr, cmd::RESOURCE_FLUSH, 0);
    f.r.x = g.x;
    f.r.y = g.y;
    f.r.width = g.w;
    f.r.height = g.h;
    f.resource_id = res;
    CtrlHeader r;
    Zero(&r, sizeof r);
    const uint32_t t = Send(&f, sizeof f, &r, sizeof r);
    return t == resp::OK_NODATA ? Gpu3dResult::Ok : Refused(cmd::RESOURCE_FLUSH, t);
}

uint8_t* Gpu3d::Data(uint32_t ctx, uint32_t res, uint32_t* bytes, uint32_t* stride) {
    Resource* rs = (port_ && !lost_ && Ctx(ctx)) ? Res(ctx, res) : nullptr;
    if (bytes) *bytes = rs ? rs->size : 0;
    if (stride) *stride = rs ? rs->stride : 0;
    return rs ? rs->mem : nullptr;
}

Gpu3dResult Gpu3d::Transfer(uint32_t ctx, uint32_t res, const Region* region, bool to_host, Ticket* ticket) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx)) return Gpu3dResult::BadContext;
    Resource* rs = Res(ctx, res);
    if (!rs) return Gpu3dResult::BadResource;
    // virglrenderer answers a depth read-back but returns zeros: refuse it
    if (!to_host && rs->kind == ResourceKind::Depth) return Gpu3dResult::BadArgs;
    const bool staged = rs->stage != 0;
    if (!rs->mem && !staged) return Gpu3dResult::BadArgs;       // a Scanout, or Weights without a Stage
    const bool buffer = IsBuffer(rs->kind);
    Region g = { 0, 0, rs->width, rs->height };
    if (region) g = *region;
    if (g.w == 0 || g.h == 0 || g.x > rs->width || g.w > rs->width - g.x ||
        g.y > rs->height || g.h > rs->height - g.y) return Gpu3dResult::BadArgs;
    if (staged && (g.w != rs->width || (uint64_t)g.h * rs->stride > res_[rs->stage - 1].size)) return Gpu3dResult::BadArgs;
    TransferHost3d t;
    Zero(&t, sizeof t);
    const uint32_t type = to_host ? cmd::TRANSFER_TO_HOST_3D : cmd::TRANSFER_FROM_HOST_3D;
    Header(&t.hdr, type, ctx);
    t.box.x = g.x;
    t.box.y = g.y;
    t.box.w = g.w;
    t.box.h = g.h;
    t.box.d = 1;
    t.offset = staged ? 0 : buffer ? g.x : (uint64_t)g.y * rs->stride + (uint64_t)g.x * (rs->stride / rs->width);
    t.resource_id = res;
    t.stride = rs->stride;
    if (ticket) return Post(&t, sizeof t, !to_host, ticket);
    uint32_t answer;
    if (to_host) {
        CtrlHeader r;
        Zero(&r, sizeof r);
        answer = Send(&t, sizeof t, &r, sizeof r);
    } else {
        Gpu3dResult bad;
        answer = SendFenced(&t, sizeof t, &bad);
        if (bad != Gpu3dResult::Ok) return bad;
    }
    if (answer != resp::OK_NODATA) return Refused(type, answer);
    ++stats_.transfers;
    return Gpu3dResult::Ok;
}

Gpu3dResult Gpu3d::Upload(uint32_t ctx, uint32_t res, const Region* region) {
    return Transfer(ctx, res, region, true);
}

Gpu3dResult Gpu3d::Download(uint32_t ctx, uint32_t res, const Region* region) {
    return Transfer(ctx, res, region, false);
}

Gpu3dResult Gpu3d::Fence(uint32_t ctx) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx)) return Gpu3dResult::BadContext;
    CmdSubmit s;
    Zero(&s, sizeof s);
    Header(&s.hdr, cmd::SUBMIT_3D, ctx);
    Gpu3dResult bad;
    const uint32_t t = SendFenced(&s, sizeof s, &bad);
    if (bad != Gpu3dResult::Ok) return bad;
    if (t != resp::OK_NODATA) return Refused(cmd::SUBMIT_3D, t);
    return Gpu3dResult::Ok;
}

Gpu3dResult Gpu3d::Submit(uint32_t ctx, const uint32_t* dwords, uint32_t count) {
    return SubmitWork(ctx, dwords, count, nullptr);
}

Gpu3dResult Gpu3d::SubmitWork(uint32_t ctx, const uint32_t* dwords, uint32_t count, Ticket* ticket) {
    if (!port_) return Gpu3dResult::NotReady;
    if (lost_) return Gpu3dResult::Lost;
    if (!Ctx(ctx)) return Gpu3dResult::BadContext;
    if (!dwords || count == 0 || count > kMaxSubmitDwords) return Gpu3dResult::BadArgs;
    // Whole commands only, counting the draws
    uint32_t draws = 0;
    for (uint32_t i = 0; i < count;) {
        const uint32_t len = virgl_cmd::LengthOf(dwords[i]);
        if (len > count - i - 1) return Gpu3dResult::BadArgs;
        if (virgl_cmd::CommandOf(dwords[i]) == virgl_cmd::DRAW_VBO) ++draws;
        i += len + 1;
    }
    CmdSubmit* s = (CmdSubmit*)cmd_;
    Zero(s, sizeof *s);
    Header(&s->hdr, cmd::SUBMIT_3D, ctx);
    s->size = count * 4;
    uint32_t* body = (uint32_t*)(cmd_ + sizeof *s);
    for (uint32_t i = 0; i < count; ++i) body[i] = dwords[i];
    if (ticket) {
        const Gpu3dResult p = Post(cmd_, (uint32_t)sizeof *s + count * 4, true, ticket);
        if (p != Gpu3dResult::Ok) return p;
    } else {
        CtrlHeader r;
        Zero(&r, sizeof r);
        const uint32_t t = Send(cmd_, (uint32_t)sizeof *s + count * 4, &r, sizeof r);
        if (t != resp::OK_NODATA) return Refused(cmd::SUBMIT_3D, t);
    }
    ++stats_.submits;
    stats_.draws += draws;
    return Gpu3dResult::Ok;
}

namespace {

struct TestResource {
    ResourceKind kind;
    uint32_t width, height;
};

// One of each kind: small, but a texture of several pages and rows
constexpr TestResource kTest[4] = {
    { ResourceKind::Vertex, 4096 + 100, 1 },
    { ResourceKind::Index, 1536, 1 },
    { ResourceKind::Color, 64, 48 },
    { ResourceKind::Depth, 64, 48 },
};

uint8_t Pattern(uint32_t i, uint32_t kind, uint32_t cycle) {
    return (uint8_t)(i * 31u + (i >> 8) * 7u + kind * 53u + cycle * 11u + 1u);
}

bool Stop(SelfTestReport* out, Gpu3dResult r, const char* step, ResourceKind k) {
    out->result = r;
    out->step = step;
    out->kind = k;
    return false;
}

} // namespace

bool SelfTest(Gpu3d& gpu, uint32_t cycles, SelfTestReport* out) {
    Zero(out, sizeof *out);
    const Gpu3d::Stats before = gpu.GetStats();
    for (uint32_t cycle = 0; cycle < cycles; ++cycle) {
        uint32_t ctx = 0;
        Gpu3dResult r = gpu.OpenContext("kos-res-test", &ctx);
        if (r != Gpu3dResult::Ok) return Stop(out, r, "open", ResourceKind::Vertex);
        uint32_t ids[4] = {};
        const char* step = nullptr;
        ResourceKind kind = ResourceKind::Vertex;
        for (uint32_t k = 0; k < 4 && !step; ++k) {
            kind = kTest[k].kind;
            r = gpu.CreateResource(ctx, kind, kTest[k].width, kTest[k].height, &ids[k]);
            if (r != Gpu3dResult::Ok) { step = "create"; break; }
            uint32_t n = 0;
            uint8_t* d = gpu.Data(ctx, ids[k], &n);
            for (uint32_t i = 0; i < n; ++i) d[i] = Pattern(i, k, cycle);
            r = gpu.Upload(ctx, ids[k]);
            if (r != Gpu3dResult::Ok) step = "upload";
        }
        if (!step) {
            r = gpu.Fence(ctx);
            if (r != Gpu3dResult::Ok) step = "fence";
        }
        for (uint32_t k = 0; k < 4 && !step; ++k) {
            kind = kTest[k].kind;
            if (kind == ResourceKind::Depth) continue;      // cannot be read back
            uint32_t n = 0;
            uint8_t* d = gpu.Data(ctx, ids[k], &n);
            Zero(d, n);
            r = gpu.Download(ctx, ids[k]);
            if (r != Gpu3dResult::Ok) { step = "download"; break; }
            for (uint32_t i = 0; i < n; ++i) {
                if (d[i] == Pattern(i, k, cycle)) continue;
                out->mismatch_offset = i;
                out->mismatch_got = d[i];
                out->mismatch_want = Pattern(i, k, cycle);
                r = Gpu3dResult::Mismatch;
                step = "compare";
                break;
            }
        }
        const Gpu3dResult closed = gpu.CloseContext(ctx);
        if (step) return Stop(out, r, step, kind);
        if (closed != Gpu3dResult::Ok) return Stop(out, closed, "close", ResourceKind::Vertex);
        ++out->cycles_done;
    }
    const Gpu3d::Stats& after = gpu.GetStats();
    out->resources = after.created - before.created;
    out->transfers = after.transfers - before.transfers;
    out->fences = after.fences - before.fences;
    // Nothing may be left behind
    if (after.resources != before.resources || after.bytes != before.bytes || after.device_bytes != before.device_bytes ||
        after.contexts != before.contexts) {
        return Stop(out, Gpu3dResult::Mismatch, "leak", ResourceKind::Vertex);
    }
    out->result = Gpu3dResult::Ok;
    return true;
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
