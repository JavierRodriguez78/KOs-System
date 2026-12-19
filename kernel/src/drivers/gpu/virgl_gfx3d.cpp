// gfx3d contexts on VirGL (#51): see include/drivers/gpu/virgl_gfx3d.hpp and
// kernel/docs/gfx3d.md#backends.

#include <drivers/gpu/virgl_gfx3d.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

Gpu3dResult Gfx3dContext::Open(Gpu3d& gpu, const kos_g3d_target_t& target, bool with_depth,
                               Frames frames, uint32_t desktop) {
    *this = Gfx3dContext();
    target_ = target;
    frames_ = frames;
    if (frames == Frames::OnDevice && !desktop) return Keep(Gpu3dResult::BadArgs);
    return Keep(scene_.Open(gpu, target.width, target.height, with_depth, frames == Frames::OnDevice ? desktop : 0));
}

void Gfx3dContext::Close(Gpu3d& gpu) {
    scene_.Close(gpu);
    if (failure_ == Gpu3dResult::Ok) failure_ = Gpu3dResult::BadContext;
}

Gpu3dResult Gfx3dContext::Clear(Gpu3d& gpu, uint32_t flags, uint32_t color) {
    if (failure_ != Gpu3dResult::Ok) return Gpu3dResult::Lost;
    return Keep(scene_.Clear(gpu, flags, color));
}

void Gfx3dContext::Cleared(uint32_t flags, uint32_t color) {
    if (!(flags & KOS_G3D_CLEAR_COLOR) || failure_ != Gpu3dResult::Ok || frames_ != Frames::Program) return;
    color &= 0xFFFFFFu;
    uint32_t stride = 0;
    uint8_t* copy = scene_.Pixels(&stride);
    for (uint32_t y = 0; y < target_.height; ++y) {
        uint32_t* ours = (uint32_t*)(copy + y * stride);
        uint32_t* theirs = (uint32_t*)((uint8_t*)target_.pixels + y * target_.stride);
        for (uint32_t x = 0; x < target_.width; ++x) ours[x] = theirs[x] = color;
    }
    first_ = last_ = 0;
    unknown_ = false;
}

void Gfx3dContext::TakePixels() {
    if (failure_ != Gpu3dResult::Ok || frames_ != Frames::Program) return;
    uint32_t stride = 0;
    uint8_t* copy = scene_.Pixels(&stride);
    uint32_t first = target_.height, last = 0;
    for (uint32_t y = 0; y < target_.height; ++y) {
        uint32_t* ours = (uint32_t*)(copy + y * stride);
        const uint32_t* theirs = (const uint32_t*)((const uint8_t*)target_.pixels + y * target_.stride);
        bool changed = unknown_;
        for (uint32_t x = 0; x < target_.width; ++x) {
            if (!((ours[x] ^ theirs[x]) & 0xFFFFFFu)) continue;
            ours[x] = theirs[x];
            changed = true;
        }
        if (!changed) continue;
        if (y < first) first = y;
        last = y + 1;
    }
    first_ = first;
    last_ = last;
    unknown_ = false;
}

Gpu3dResult Gfx3dContext::Draw(Gpu3d& gpu, const SceneDraw& draw) {
    if (failure_ != Gpu3dResult::Ok) return Gpu3dResult::Lost;
    if (first_ < last_) {
        const Gpu3dResult r = scene_.UploadRows(gpu, first_, last_ - first_);
        if (r != Gpu3dResult::Ok) return Keep(r);
        first_ = last_ = 0;
    }
    return Keep(scene_.Draw(gpu, draw));
}

Gpu3dResult Gfx3dContext::ReadBack(Gpu3d& gpu) {
    if (failure_ != Gpu3dResult::Ok) return Gpu3dResult::Lost;
    return Keep(scene_.ReadBack(gpu));
}

Gpu3dResult Gfx3dContext::Swap(Gpu3d& gpu) {
    if (failure_ != Gpu3dResult::Ok) return Gpu3dResult::Lost;
    return Keep(scene_.Swap(gpu));
}

void Gfx3dContext::GivePixels() {
    if (failure_ != Gpu3dResult::Ok) return;
    uint32_t stride = 0;
    const uint8_t* copy = scene_.Pixels(&stride);
    for (uint32_t y = 0; y < target_.height; ++y) {
        const uint32_t* ours = (const uint32_t*)(copy + y * stride);
        uint32_t* theirs = (uint32_t*)((uint8_t*)target_.pixels + y * target_.stride);
        for (uint32_t x = 0; x < target_.width; ++x) theirs[x] = ours[x] & 0xFFFFFFu;
    }
}

// ------------------------------------------------------------- the table

Gpu3dResult Gfx3dTable::Open(Gpu3d& gpu, const kos_g3d_target_t& target, bool with_depth,
                             uint32_t space, uint32_t thread, uint32_t* handle,
                             Frames frames, uint32_t desktop) {
    *handle = 0;
    for (uint32_t i = 0; i < kMax; ++i) {
        Slot& s = slots_[i];
        if (s.used) continue;
        const Gpu3dResult r = s.context.Open(gpu, target, with_depth, frames, desktop);
        if (r != Gpu3dResult::Ok) return r;
        s.used = true;
        s.space = space;
        s.thread = thread;
        s.generation = (s.generation + 1) & 0xFFFFFFu;
        *handle = s.generation << 8 | (i + 1);
        return r;
    }
    return Gpu3dResult::TooMany;
}

Gfx3dContext* Gfx3dTable::Find(uint32_t handle, uint32_t space) {
    const uint32_t i = (handle & 0xFF) - 1;
    if (i >= kMax) return nullptr;
    Slot& s = slots_[i];
    return s.used && s.generation == handle >> 8 && s.space == space ? &s.context : nullptr;
}

uint32_t Gfx3dTable::Front(uint32_t handle) const {
    const uint32_t i = (handle & 0xFF) - 1;
    if (i >= kMax || !slots_[i].used || slots_[i].generation != handle >> 8) return 0;
    return slots_[i].context.Front();
}

void Gfx3dTable::CloseSlot(Gpu3d& gpu, Slot& s) {
    s.context.Close(gpu);
    s.used = false;
}

void Gfx3dTable::Close(Gpu3d& gpu, uint32_t handle, uint32_t space) {
    if (Find(handle, space)) CloseSlot(gpu, slots_[(handle & 0xFF) - 1]);
}

void Gfx3dTable::CloseSpace(Gpu3d& gpu, uint32_t space) {
    for (Slot& s : slots_) if (s.used && s.space == space) CloseSlot(gpu, s);
}

void Gfx3dTable::CloseThread(Gpu3d& gpu, uint32_t thread) {
    for (Slot& s : slots_) if (s.used && s.thread == thread) CloseSlot(gpu, s);
}

uint32_t Gfx3dTable::Count() const {
    uint32_t n = 0;
    for (const Slot& s : slots_) n += s.used;
    return n;
}

uint32_t Gfx3dTable::CountSpace(uint32_t space) const {
    uint32_t n = 0;
    for (const Slot& s : slots_) n += s.used && s.space == space;
    return n;
}

}}}} // namespace kos::drivers::gpu::virtio_gpu
