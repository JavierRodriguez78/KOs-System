#ifndef KOS_GRAPHICS_COMPOSITOR_HPP
#define KOS_GRAPHICS_COMPOSITOR_HPP

#include <common/types.hpp>
#include <graphics/framebuffer.hpp>
#include <graphics/render_backend.hpp>

namespace kos { 
    namespace gfx {

        struct Rect { uint32_t x, y, w, h; };

        // Very simple window descriptor (no input yet)
        struct WindowDesc {
            uint32_t x, y, w, h;
            uint32_t bg;   // ARGB
            const char* title; // optional
        };

        class Compositor {
        public:
            static bool Initialize();
            static void Shutdown();
            static bool IsUsingGpuBackend();
            static const char* BackendName();

            // Begin a new frame (clears backbuffer with wallpaper color)
            static void BeginFrame(uint32_t wallpaper);
            // Draw window chrome: drop shadow, frame, title bar and control buttons.
            // `focused` selects the active/inactive title bar style.
            // `titleInset` pixels are left free before the title (for its icon).
            static void DrawWindow(const WindowDesc& win, bool focused = true, uint8_t bodyOpacity = 255,
                                   uint32_t titleInset = 0);
            // Present backbuffer to the real framebuffer
            static void EndFrame();

            // Draw a single 8x8 glyph into backbuffer at x,y with fg/bg colors (ARGB).
            // A bgARGB with zero alpha (e.g. 0) leaves background pixels untouched.
            static void DrawGlyph8x8(uint32_t x, uint32_t y, const uint8_t glyph[8], uint32_t fgARGB, uint32_t bgARGB);

            // Fill a rectangle in backbuffer with a solid color (clamped to screen)
            static void FillRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color);

            // Copy a w x h image of opaque pixels (0xFFRRGGBB, `pitchPixels` per
            // row) to x,y, one pixel per screen pixel. Respects the clip rect.
            static void DrawImage(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                  const uint32_t* pixels, uint32_t pitchPixels);

            // Show a frame a 3D device holds (#52) at x,y, one pixel per screen
            // pixel: `surface` is a gfx3d_device handle. What is drawn over it
            // later covers it. Black when the desktop is not drawn by that
            // device. Respects the clip rect.
            static void DrawSurface(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t surface);
            // A surface on the screen has a new frame. From any thread
            static void SurfaceChanged();
            // Shows those frames, and the mouse pointer where it is now,
            // without drawing the desktop again. Does nothing without news
            static void RefreshSurfaces();

            // Fill a rectangle with a vertical gradient from `top` to `bottom` (respects clip)
            static void FillGradientV(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t top, uint32_t bottom);

            // Darken already-drawn pixels in a rectangle; amount 0..255 (255 = black). Respects clip.
            static void DarkenRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t amount);

            // Soft drop shadow along the right and bottom edges of a rectangle.
            static void DrawDropShadow(uint32_t x, uint32_t y, uint32_t w, uint32_t h);

            // Clip drawing operations to a window client region.
            static void SetClipRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
            static void ClearClipRect();

        private:
            static bool s_ready;
            static bool s_gpu_backend;
            static uint32_t* s_backbuf; // backbuffer mapped to system RAM
            static uint32_t s_pitchBytes; // bytes per row in framebuffer
            static uint32_t s_width, s_height;
        };

    }

}

#endif // KOS_GRAPHICS_COMPOSITOR_HPP
