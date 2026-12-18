#ifndef KOS_DRIVERS_GPU_VIRGL_SCENE_HPP
#define KOS_DRIVERS_GPU_VIRGL_SCENE_HPP

// Drawing what <kos/gfx3d.h> draws, with VirGL (#50): triangles with a
// matrix, depth, back-face culling, and colors or a texture. The rules are
// gfx3d's (coverage, culling, depth, sampling), not the bits: how close the
// pixels are is in kernel/docs/virtio_gpu.md#depth-and-textures.
//
// Protocol logic over Gpu3d, as virgl_draw. No floating point is executed.

#include <kos/gfx3d.h>
#include <drivers/gpu/virgl_draw.hpp>

namespace kos { namespace drivers { namespace gpu { namespace virtio_gpu {

// One draw call. Its arguments are gfx3d's, already checked by the caller:
// counts are multiples of 3, indices below vertex_count, the texture valid.
struct SceneDraw {
    const kos_g3d_mat4_t*    mvp;       // projection * view * model
    uint32_t                 cull;      // KOS_G3D_CULL_*
    const kos_g3d_texture_t* texture;   // nullptr: vertex colors
    const kos_g3d_vertex_t*  vertices;
    uint32_t                 vertex_count;
    const uint16_t*          indices;   // nullptr: consecutive vertices
    uint32_t                 index_count;
    bool                     modulate = false;  // the texture times the vertex colors
};

class Scene3d {
public:
    // A context with a color target, a depth buffer if asked for, and the
    // state. On failure nothing is kept
    // share_with: a context that shows the frames (#52), or 0. Then there are
    // two color targets: one to draw into while the other is shown
    Gpu3dResult Open(Gpu3d& gpu, uint32_t width, uint32_t height, bool with_depth, uint32_t share_with = 0);
    void Close(Gpu3d& gpu);
    uint32_t Context() const { return ctx_; }
    // With share_with: the frame drawn becomes Front(), and the next goes to
    // the other target, whose contents are some older frame. Commands run
    // in the order they are sent, whatever their context: what uses Front()
    // sees this frame whole, and before the next one overwrites it
    Gpu3dResult Swap(Gpu3d& gpu);
    uint32_t Front() const { return front_; }           // a resource, 0 before the first Swap

    // flags: KOS_G3D_CLEAR_*; color: 0x00RRGGBB
    Gpu3dResult Clear(Gpu3d& gpu, uint32_t flags, uint32_t color);
    // Vertices and textures are copied before it returns. One that fails may
    // have drawn a part: many vertices go in several commands
    Gpu3dResult Draw(Gpu3d& gpu, const SceneDraw& draw);
    // The target -> Pixels(), after all the drawing. XRGB8888 with an
    // undefined top byte, top row first. Valid until Close
    Gpu3dResult ReadBack(Gpu3d& gpu);
    // Rows of Pixels() -> the target: what something else drew there
    Gpu3dResult UploadRows(Gpu3d& gpu, uint32_t first, uint32_t count);
    uint8_t* Pixels(uint32_t* stride = nullptr) { if (stride) *stride = stride_; return pixels_; }
    const uint8_t* Pixels(uint32_t* stride = nullptr) const { if (stride) *stride = stride_; return pixels_; }
    uint32_t Draws() const { return draws_; }           // DRAW_VBO commands the device took
    uint32_t TextureUploads() const { return uploads_; }

    static constexpr uint32_t kBatch = 3072;            // vertices in the buffer, a multiple of 3
    static constexpr uint32_t kTextures = 4;            // kept on the device

private:
    // A texture on the device. It is compared with the program's texels at
    // every draw, and sent again only when they changed
    struct Texture {
        uint32_t resource;                              // 0: free
        const uint32_t* source;
        uint32_t width, height, stride;
        uint32_t used;                                  // the draw that last used it
    };
    Gpu3dResult Use(Gpu3d& gpu, const kos_g3d_texture_t& t, uint32_t* slot);
    Gpu3dResult Drop(Gpu3d& gpu, uint32_t slot);

    uint32_t ctx_ = 0, color_ = 0, depth_ = 0, vertices_ = 0;
    uint32_t front_ = 0, other_ = 0;                    // other_: the target not drawn into
    bool second_ = false;                               // drawing into the second one
    uint32_t stride_ = 0, width_ = 0;
    uint8_t* pixels_ = nullptr;
    uint8_t* batch_ = nullptr;
    uint32_t used_ = 0;                                 // vertices of it the device may still read
    uint32_t draws_ = 0, uploads_ = 0, clock_ = 0;
    Texture textures_[kTextures] = {};
};

// The check of all that: one scene drawn twice, by the device and by the
// CPU renderer (libgfx3d), then compared pixel by pixel. A textured cube, a
// triangle through it, a tilted textured floor and, behind them, a wall whose
// texture is tinted by its vertex colours (KOS_G3D_TEXTURE_MODULATE), drawn
// nearest first, so without a depth test the floor and wall cover the rest.
//
// Two renderers never round alike, so a pixel counts as
//   same:  every channel within kTolerance of the CPU's;
//   moved: not so, but a neighbour in the CPU's picture is: an edge, of a
//          triangle or of a texel, that fell on the other side of a center;
//   wrong: anything else. A face seen almost edge on, thinner than a pixel,
//          can show in one picture only: that gives one or two.
// Right means at most kMaxWrong wrong and at most 1 in kMovedShare moved.
struct SceneReport {
    Gpu3dResult result;
    const char* step;           // what failed ("open", "draw", "read", "compare", "leak"), or nullptr
    uint32_t same, moved, wrong;
    uint32_t drawn;             // pixels of the CPU's picture that are not background
    uint32_t draws;
    uint32_t bad_x, bad_y, got, want;   // the first wrong pixel
};

class SceneCheck {
public:
    static constexpr uint32_t kWidth = 200, kHeight = 150;
    static constexpr int32_t  kTolerance = 3;           // of 255
    static constexpr uint32_t kMaxWrong = 6;            // of 30000
    static constexpr uint32_t kMovedShare = 100;        // 1%
    static constexpr uint32_t kWorkBytes = kWidth * kHeight * 4 * 2;
    static constexpr int32_t  kBootAngle = 5000;        // KOS_G3D_TURN units

    // work: kWorkBytes, 4-byte aligned, for the CPU's picture and depth
    Gpu3dResult Open(Gpu3d& gpu, uint32_t* work);
    void Close(Gpu3d& gpu);
    uint32_t Context() const { return scene_.Context(); }
    // Angle of the cube. Both draw the same calls
    Gpu3dResult DrawDevice(Gpu3d& gpu, int32_t angle);
    Gpu3dResult ReadDevice(Gpu3d& gpu) { return scene_.ReadBack(gpu); }
    void DrawCpu(int32_t angle);
    void Compare(SceneReport* out) const;               // result, step and the pixel counts
    const uint8_t* DevicePixels(uint32_t* stride) const { return scene_.Pixels(stride); }
    const uint32_t* CpuPixels() const { return cpu_; }
    uint32_t Draws() const { return scene_.Draws(); }

private:
    Scene3d scene_;
    uint32_t* cpu_ = nullptr;
};

// The boot check: open, draw both, compare, close. Nothing is left behind
bool SceneTest(Gpu3d& gpu, uint32_t* work, SceneReport* out);

}}}} // namespace kos::drivers::gpu::virtio_gpu

#endif
