#ifndef KOS_DRIVERS_GPU_VIRGL_GFX3D_HPP
#define KOS_DRIVERS_GPU_VIRGL_GFX3D_HPP

// The contexts programs open through <kos/gfx3d.h>, on VirGL (#51). Each is
// a Scene3d plus the program's color buffer: what the device draws is copied
// there, and what the program wrote there is sent to the device first, so
// both renderers see the same buffer.
//
// Here is the part without locks or scheduler, tested on the host;
// src/drivers/gpu/gfx3d_device.cpp connects it to the driver and libgfx3d.

#include <drivers/gpu/virgl_scene.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

// The steps marked (device) use the GPU and need the driver's 3D lock. The
// others touch memory only, in the program's address space. After a step
// fails the context is finished: every later device step returns Lost.
class Gfx3dContext {
public:
    Gpu3dResult Open(Gpu3d& gpu, const kos_g3d_target_t& target, bool with_depth);      // (device)
    void Close(Gpu3d& gpu);                                                             // (device)

    Gpu3dResult Clear(Gpu3d& gpu, uint32_t flags, uint32_t color);                      // (device)
    void Cleared(uint32_t flags, uint32_t color);       // after Clear: the same in the program's buffer

    // A draw is these four, in order. The program's buffer changes only in
    // the last, so a draw that fails leaves it alone
    void TakePixels();                                  // what the program wrote since
    Gpu3dResult Draw(Gpu3d& gpu, const SceneDraw& draw);                                // (device)
    Gpu3dResult ReadBack(Gpu3d& gpu);                                                   // (device)
    void GivePixels();

    const kos_g3d_target_t& Target() const { return target_; }
    Gpu3dResult Failure() const { return failure_; }    // the first one, or Ok
    uint32_t Draws() const { return scene_.Draws(); }

private:
    Gpu3dResult Keep(Gpu3dResult r) { if (failure_ == Gpu3dResult::Ok) failure_ = r; return r; }

    Scene3d scene_;
    kos_g3d_target_t target_ = {};
    Gpu3dResult failure_ = Gpu3dResult::Ok;
    // Rows [first_, last_) of the copy are newer than the device's
    uint32_t first_ = 0, last_ = 0;
    bool unknown_ = true;           // the device's target was never written
};

// Who has which context. Every call needs the 3D lock
class Gfx3dTable {
public:
    static constexpr uint32_t kMax = 8;

    // space, thread: who opens it. handle: never 0, not reused soon
    Gpu3dResult Open(Gpu3d& gpu, const kos_g3d_target_t& target, bool with_depth,
                     uint32_t space, uint32_t thread, uint32_t* handle);
    // nullptr: not a context of that address space
    Gfx3dContext* Find(uint32_t handle, uint32_t space);
    void Close(Gpu3d& gpu, uint32_t handle, uint32_t space);
    void CloseSpace(Gpu3d& gpu, uint32_t space);        // a program ended
    // For the owners that were killed: the thread of entry i (0: free)
    uint32_t Thread(uint32_t i) const { return i < kMax && slots_[i].used ? slots_[i].thread : 0; }
    void CloseThread(Gpu3d& gpu, uint32_t thread);
    uint32_t Count() const;

private:
    struct Slot {
        bool used = false;
        uint32_t generation = 0, space = 0, thread = 0;
        Gfx3dContext context;
    };
    void CloseSlot(Gpu3d& gpu, Slot& s);
    Slot slots_[kMax];
};

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
