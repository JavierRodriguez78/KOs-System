#ifndef KOS_DRIVERS_GPU_VIRGL_GFX3D_HPP
#define KOS_DRIVERS_GPU_VIRGL_GFX3D_HPP

// The contexts programs open through <kos/gfx3d.h>, on VirGL (#51). Each is
// a Scene3d plus the program's color buffer: what the device draws is copied
// there, and what the program wrote there is sent to the device first, so
// both renderers see the same buffer.
//
// Here is the part without locks or scheduler, tested on the host;
// src/drivers/gpu/gfx3d_device.cpp connects it to the driver and libgfx3d.
//
// A program that leaves its pixels to the device (KOS_G3D_FLAG_DEVICE_PIXELS,
// #52) does not see the result of each draw in its buffer. Its frames are
// shown where they were drawn, or, when the desktop cannot do that, copied
// to its buffer once a frame: the diagnostic copy.

#include <drivers/gpu/virgl_scene.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

// Where the program's frames go
enum class Frames : uint8_t {
    Program,            // its buffer holds the result of every call
    Copied,             // its buffer gets each frame when it is shown
    OnDevice,           // never in memory: the desktop draws with Front()
};

// The steps marked (device) use the GPU and need the driver's 3D lock. The
// others touch memory only, in the program's address space. After a step
// fails the context is finished: every later device step returns Lost.
class Gfx3dContext {
public:
    // desktop: the context that shows the frames, for OnDevice (device)
    Gpu3dResult Open(Gpu3d& gpu, const kos_g3d_target_t& target, bool with_depth,
                     Frames frames = Frames::Program, uint32_t desktop = 0);
    void Close(Gpu3d& gpu);                                                             // (device)

    Gpu3dResult Clear(Gpu3d& gpu, uint32_t flags, uint32_t color);                      // (device)
    void Cleared(uint32_t flags, uint32_t color);       // after Clear: the same in the program's buffer

    // A draw is these four, in order. The program's buffer changes only in
    // the last, so a draw that fails leaves it alone. Except for
    // Frames::Program a draw is Draw alone, and a Copied frame ends with
    // the last two
    void TakePixels();                                  // what the program wrote since
    Gpu3dResult Draw(Gpu3d& gpu, const SceneDraw& draw);                                // (device)
    Gpu3dResult ReadBack(Gpu3d& gpu);                                                   // (device)
    void GivePixels();
    // Ends an OnDevice frame: it is Front() until the next one
    Gpu3dResult Swap(Gpu3d& gpu);                                                       // (device)
    uint32_t Front() const { return failure_ == Gpu3dResult::Ok ? scene_.Front() : 0; }
    Frames Where() const { return frames_; }

    const kos_g3d_target_t& Target() const { return target_; }
    Gpu3dResult Failure() const { return failure_; }    // the first one, or Ok
    uint32_t Draws() const { return scene_.Draws(); }

private:
    Gpu3dResult Keep(Gpu3dResult r) { if (failure_ == Gpu3dResult::Ok) failure_ = r; return r; }

    Scene3d scene_;
    kos_g3d_target_t target_ = {};
    Gpu3dResult failure_ = Gpu3dResult::Ok;
    Frames frames_ = Frames::Program;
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
                     uint32_t space, uint32_t thread, uint32_t* handle,
                     Frames frames = Frames::Program, uint32_t desktop = 0);
    // nullptr: not a context of that address space
    Gfx3dContext* Find(uint32_t handle, uint32_t space);
    // For the desktop, which shows every program's: the resource with the
    // last frame of a context, or 0 (closed, lost, nothing shown yet). Used
    // in a command sent before the lock is released, it is still there
    uint32_t Front(uint32_t handle) const;
    void Close(Gpu3d& gpu, uint32_t handle, uint32_t space);
    void CloseSpace(Gpu3d& gpu, uint32_t space);        // a program ended
    // For the owners that were killed: the thread of entry i (0: free)
    uint32_t Thread(uint32_t i) const { return i < kMax && slots_[i].used ? slots_[i].thread : 0; }
    void CloseThread(Gpu3d& gpu, uint32_t thread);
    uint32_t Count() const;
    uint32_t CountSpace(uint32_t space) const;          // those of one program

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
