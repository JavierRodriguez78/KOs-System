#include <console/logo.hpp>
#include <console/tty.hpp>
#include <common/logo.h>
#include <graphics/framebuffer.hpp>
#include <process/scheduler.hpp>
#include <drivers/vga/vga.hpp>
#ifndef KOS_BUILD_APPS
#include <graphics/terminal.hpp>
#endif

using namespace kos::console;
using namespace kos::process;
using namespace kos::drivers::vga;


namespace kos { 
    namespace console {

        // Direct decode helper at (sx,sy) without advancing a data pointer
        static inline void DecodePixelAt(uint32_t sx, uint32_t sy, uint8_t out[3]) {
            // Each pixel uses 4 bytes in header_data
            const char* p = KOS_LOGO_DATA + 4u * (sy * (uint32_t)KOS_LOGO_WIDTH + sx);
            int32_t a = (int32_t)p[0] - 33;
            int32_t b = (int32_t)p[1] - 33;
            int32_t c = (int32_t)p[2] - 33;
            int32_t d = (int32_t)p[3] - 33;
            out[0] = (uint8_t)(((a << 2) | ((b >> 4) & 0x3)) & 0xFF);
            out[1] = (uint8_t)(((((b) & 0xF) << 4) | ((c >> 2) & 0xF)) & 0xFF);
            out[2] = (uint8_t)(((((c) & 0x3) << 6) | (d & 0x3F)) & 0xFF);
        }

        // The logo as text cells. Each cell holds 2 x 2 sub-pixels in a
        // graphical terminal (its block characters, Terminal::QuarterChar),
        // or 1 x 2 in VGA text mode (CP437 half blocks). A sub-pixel is the
        // average of its part of the picture, then the nearest of the logo's
        // three colours: background, cyan (KO) or white (SYSTEM). So the
        // edges stay sharp, with no grey in between.
        namespace {

        enum Ink : uint8_t { kBack = 0, kCyan = 1, kWhite = 2 };
        constexpr uint8_t kInkColor[3] = { 0, 11, 15 };   // VGA: background, light cyan, white

        struct Box { uint32_t x0, y0, x1, y1; };

        // Where the letters are: the picture's own margins are left out
        Box Content() {
            static Box box{0, 0, 0, 0};
            if (box.x1) return box;
            uint8_t bg[3], p[3];
            DecodePixelAt(0, 0, bg);
            // Found in a local first: two shells may ask at once
            Box found{KOS_LOGO_WIDTH, KOS_LOGO_HEIGHT, 0, 0};
            for (uint32_t y = 0; y < KOS_LOGO_HEIGHT; y += 4)
                for (uint32_t x = 0; x < KOS_LOGO_WIDTH; x += 4) {
                    DecodePixelAt(x, y, p);
                    const int32_t d = (int32_t)p[0] - bg[0] + (int32_t)p[1] - bg[1] + (int32_t)p[2] - bg[2];
                    if (d < 96) continue;
                    if (x < found.x0) found.x0 = x;
                    if (y < found.y0) found.y0 = y;
                    if (x + 4 > found.x1) found.x1 = x + 4;
                    if (y + 4 > found.y1) found.y1 = y + 4;
                }
            if (!found.x1) found = Box{0, 0, KOS_LOGO_WIDTH, KOS_LOGO_HEIGHT};
            box = found;
            return found;
        }

        // The ink of the picture's region [x0, x1) x [y0, y1), in 1/16
        // pixels. `percent`: how far from the background to full brightness
        // the region must be to count as ink.
        Ink Sample(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t percent) {
            uint32_t sum[3] = {0, 0, 0};
            uint8_t p[3];
            for (int32_t j = 0; j < 4; ++j)
                for (int32_t i = 0; i < 4; ++i) {
                    const int32_t x = (x0 + (x1 - x0) * (2 * i + 1) / 8) / 16;
                    const int32_t y = (y0 + (y1 - y0) * (2 * j + 1) / 8) / 16;
                    if (x < 0 || y < 0 || x >= (int32_t)KOS_LOGO_WIDTH || y >= (int32_t)KOS_LOGO_HEIGHT)
                        DecodePixelAt(0, 0, p);
                    else
                        DecodePixelAt((uint32_t)x, (uint32_t)y, p);
                    for (int k = 0; k < 3; ++k) sum[k] += p[k];
                }
            const int32_t r = (int32_t)sum[0] / 16, g = (int32_t)sum[1] / 16, b = (int32_t)sum[2] / 16;
            // Ink where the brightest channel is `percent` of the way from the
            // background to full; cyan where blue clearly beats red. A
            // distance to the three colours would make the grey edges of the
            // white letters cyan; grey has blue no higher than red.
            uint8_t bg[3];
            DecodePixelAt(0, 0, bg);
            int32_t most = r > g ? r : g;
            if (b > most) most = b;
            int32_t back = bg[0] > bg[1] ? bg[0] : bg[1];
            if (bg[2] > back) back = bg[2];
            if (100 * (most - back) < percent * (255 - back)) return kBack;
            // Relative to the brightness: the dimmer cyan of an edge, half
            // background, is still cyan
            return 3 * (b - r) > most - back ? kCyan : kWhite;
        }

        // Small sizes count thinner strokes as ink: otherwise a bar thinner
        // than a sub-pixel (the E's arms) can vanish
        // With `beside`, the logo starts at the left edge and each of its
        // rows is padded to `cols` and followed by beside(row), then the
        // lines the logo has no row for (neofetch's layout)
        void PrintLogoCells(uint32_t cols, int32_t percent, LogoSideLine beside = nullptr,
                            uint32_t beside_lines = 0, void* ctx = nullptr) {
            if (!KOS_LOGO_DATA || KOS_LOGO_WIDTH == 0 || KOS_LOGO_HEIGHT == 0) return;
            bool quarters = false, tall = true;
            uint32_t width = 80;
#ifndef KOS_BUILD_APPS
            if (kos::gfx::Terminal::Current() != kos::gfx::Terminal::kNone) {
                quarters = true;
                tall = kos::gfx::Terminal::TallFont();
                uint32_t rows = 0;
                kos::gfx::Terminal::GetSize(width, rows);
            }
#endif
            if (cols + 2 > width) cols = width > 18 ? width - 2 : 16;
            if (cols > 96) cols = 96;
            // Sub-pixels across, and their size in the picture (1/16 pixels).
            // On the screen a quarter is 4 x 8 pixels (4 x 4 with the 8x8
            // font) and a VGA half block about 8 x 8: keep the proportions.
            const Box box = Content();
            const uint32_t across = quarters ? 2 * cols : cols;
            const int32_t step_x = (int32_t)((box.x1 - box.x0) * 16 / across);
            const int32_t step_y = quarters && tall ? 2 * step_x : step_x;
            if (step_x <= 0) return;
            uint32_t down = ((box.y1 - box.y0) * 16 + (uint32_t)step_y - 1) / (uint32_t)step_y;
            down += down & 1;                                  // two per cell
            if (down > 64) down = 64;
            const int32_t left = (int32_t)box.x0 * 16;
            const int32_t top = (int32_t)box.y0 * 16 - ((int32_t)down * step_y - (int32_t)(box.y1 - box.y0) * 16) / 2;
            const uint32_t pad = beside ? 1 : (width - cols) / 2;

            const uint8_t plain = 0x07;
            for (uint32_t row = 0; row < down / 2; ++row) {
                // This row's two lines of sub-pixels (on the stack: two
                // shells may open at once)
                Ink ink[2][192];
                for (uint32_t v = 0; v < 2; ++v)
                    for (uint32_t u = 0; u < across; ++u) {
                        const int32_t x0 = left + (int32_t)u * step_x, y0 = top + (int32_t)(2 * row + v) * step_y;
                        ink[v][u] = Sample(x0, y0, x0 + step_x, y0 + step_y, percent);
                    }
                // The last cell with something in it: no trailing spaces
                uint32_t end = 0;
                for (uint32_t c = 0; c < cols; ++c)
                    for (uint32_t k = 0; k < (quarters ? 2u : 1u); ++k) {
                        const uint32_t u = quarters ? 2 * c + k : c;
                        if (ink[0][u] != kBack || ink[1][u] != kBack) end = c + 1;
                    }
                if (beside) end = cols;                        // the text lines up
                TTY::SetAttr(plain);
                for (uint32_t s = 0; s < pad && end; ++s) TTY::PutChar(' ');
                for (uint32_t c = 0; c < end; ++c) {
                    Ink cell[4];
                    if (quarters) {
                        cell[0] = ink[0][2 * c];     cell[1] = ink[0][2 * c + 1];
                        cell[2] = ink[1][2 * c]; cell[3] = ink[1][2 * c + 1];
                    } else {
                        cell[0] = cell[1] = ink[0][c];
                        cell[2] = cell[3] = ink[1][c];
                    }
                    // One colour per cell: the one most of its inked parts have
                    uint32_t cyan = 0, white = 0;
                    for (Ink i : cell) { cyan += i == kCyan; white += i == kWhite; }
                    if (!cyan && !white) { TTY::SetAttr(plain); TTY::PutChar(' '); continue; }
                    const Ink colour = cyan >= white ? kCyan : kWhite;
                    uint8_t mask = 0;
                    for (uint32_t k = 0; k < 4; ++k)
                        if (cell[k] != kBack) mask |= (uint8_t)(1u << k);
                    uint8_t ch = 0xDB;
#ifndef KOS_BUILD_APPS
                    if (quarters) ch = kos::gfx::Terminal::QuarterChar(mask);
                    else
#endif
                    ch = mask == 3 ? 0xDF : mask == 12 ? 0xDC : 0xDB;
                    TTY::SetAttr(kInkColor[colour]);
                    TTY::PutChar((int8_t)ch);
                }
                TTY::SetAttr(plain);
                if (beside && row < beside_lines) beside(row, ctx);
                TTY::SetAttr(plain);
                TTY::PutChar('\n');
            }
            for (uint32_t row = down / 2; beside && row < beside_lines; ++row) {
                TTY::SetAttr(plain);
                for (uint32_t s = 0; s < pad + cols; ++s) TTY::PutChar(' ');
                beside(row, ctx);
                TTY::SetAttr(plain);
                TTY::PutChar('\n');
            }
            TTY::SetAttr(plain);
        }

        }  // namespace

        void PrintLogoBlockArt() { PrintLogoCells(48, 50); }

        void PrintLogoCompact() { PrintLogoCells(30, 30); }

        void PrintLogoBeside(uint32_t cols, LogoSideLine line, uint32_t lines, void* ctx) {
            PrintLogoCells(cols, 30, line, lines, ctx);
        }

        // The logo as 32-bit pixels for the screen: the letters and a margin
        // of a tenth around them, scaled down so that each pixel is the
        // average of 4 x 4 points of its part of the picture (smooth edges,
        // no steps). Built once, by the first thread that asks; the others
        // wait for it.
        const uint32_t* LogoImage(uint32_t& width, uint32_t& height) {
            static uint32_t pixels[kLogoImageW * kLogoImageH];
            static uint32_t h = 0;
            static volatile uint32_t claimed = 0, ready = 0;
            width = kLogoImageW;
            // The first to swap `claimed` to 1 builds it (xchg: the kernel's
            // i386 target has no compare-and-swap helper)
            uint32_t was = 1;
            if (!ready) __asm__ __volatile__("xchgl %0, %1" : "+r"(was), "+m"(claimed) :: "memory");
            else was = 1;
            if (!ready && was == 0) {
                const Box box = Content();
                const uint32_t bw = box.x1 - box.x0, bh = box.y1 - box.y0;
                // The region shown, in the picture: the letters and the margin
                const int32_t mx = (int32_t)(bw / 10), my = (int32_t)(bh / 10);
                const int32_t rx = (int32_t)box.x0 - mx, ry = (int32_t)box.y0 - my;
                const int32_t rw = (int32_t)bw + 2 * mx, rh = (int32_t)bh + 2 * my;
                uint32_t rows = kLogoImageW * (uint32_t)rh / (uint32_t)rw;   // 32-bit: no libgcc division
                if (rows > kLogoImageH) rows = kLogoImageH;
                uint8_t bg[3], p[3];
                DecodePixelAt(0, 0, bg);
                for (uint32_t y = 0; y < rows; ++y) {
                    for (uint32_t x = 0; x < kLogoImageW; ++x) {
                        uint32_t sum[3] = {0, 0, 0};
                        for (uint32_t j = 0; j < 4; ++j)
                            for (uint32_t i = 0; i < 4; ++i) {
                                // Points at 1/8, 3/8, 5/8 and 7/8 of the pixel
                                const int32_t sx = rx + (int32_t)(((8 * x + 2 * i + 1) * (uint32_t)rw) / (8 * kLogoImageW));
                                const int32_t sy = ry + (int32_t)(((8 * y + 2 * j + 1) * (uint32_t)rh) / (8 * rows));
                                if (sx < 0 || sy < 0 || sx >= (int32_t)KOS_LOGO_WIDTH || sy >= (int32_t)KOS_LOGO_HEIGHT) {
                                    for (int k = 0; k < 3; ++k) sum[k] += bg[k];
                                } else {
                                    DecodePixelAt((uint32_t)sx, (uint32_t)sy, p);
                                    for (int k = 0; k < 3; ++k) sum[k] += p[k];
                                }
                            }
                        pixels[y * kLogoImageW + x] = 0xFF000000u | (sum[0] / 16) << 16 | (sum[1] / 16) << 8 | (sum[2] / 16);
                    }
                    if ((y & 31) == 31) kos::process::SchedulerAPI::SleepThread(1);   // let others run
                }
                h = rows;
                __asm__ __volatile__("" ::: "memory");
                ready = 1;
            } else {
                while (!ready) kos::process::SchedulerAPI::SleepThread(1);
            }
            height = h;
            return pixels;
        }

        uint32_t LogoBackground() {
            uint8_t bg[3];
            DecodePixelAt(0, 0, bg);
            return 0xFF000000u | (uint32_t)bg[0] << 16 | (uint32_t)bg[1] << 8 | bg[2];
        }

        uint32_t LogoOver(uint32_t* out, uint32_t width, uint32_t max_height, uint32_t backdrop) {
            if (!out || width == 0 || max_height == 0) return 0;
            const Box box = Content();
            const uint32_t bw = box.x1 - box.x0, bh = box.y1 - box.y0;
            if (bw == 0 || bh == 0) return 0;
            uint32_t rows = width * bh / bw;
            if (rows > max_height) rows = max_height;
            if (rows == 0) return 0;
            uint8_t bg[3], p[3];
            DecodePixelAt(0, 0, bg);
            int32_t back = bg[0] > bg[1] ? bg[0] : bg[1];
            if (bg[2] > back) back = bg[2];
            const int32_t to[3] = { (int32_t)(backdrop >> 16 & 0xFF), (int32_t)(backdrop >> 8 & 0xFF), (int32_t)(backdrop & 0xFF) };
            for (uint32_t y = 0; y < rows; ++y)
                for (uint32_t x = 0; x < width; ++x) {
                    int32_t sum[3] = {0, 0, 0};
                    for (uint32_t j = 0; j < 4; ++j)
                        for (uint32_t i = 0; i < 4; ++i) {
                            const uint32_t sx = box.x0 + ((8 * x + 2 * i + 1) * bw) / (8 * width);
                            const uint32_t sy = box.y0 + ((8 * y + 2 * j + 1) * bh) / (8 * rows);
                            DecodePixelAt(sx < KOS_LOGO_WIDTH ? sx : KOS_LOGO_WIDTH - 1,
                                          sy < KOS_LOGO_HEIGHT ? sy : KOS_LOGO_HEIGHT - 1, p);
                            for (int k = 0; k < 3; ++k) sum[k] += p[k];
                        }
                    // The pixel is the background plus a share `a` of a
                    // letter: keep that share and swap the background, so
                    // out = avg + (backdrop - bg) * (1 - a)
                    int32_t avg[3], most = 0;
                    for (int k = 0; k < 3; ++k) { avg[k] = sum[k] / 16; if (avg[k] > most) most = avg[k]; }
                    int32_t a = back < 255 ? 256 * (most - back) / (255 - back) : 256;
                    if (a < 0) a = 0;
                    if (a > 256) a = 256;
                    uint32_t c = 0xFF000000u;
                    for (int k = 0; k < 3; ++k) {
                        int32_t v = avg[k] + (to[k] - bg[k]) * (256 - a) / 256;
                        if (v < 0) v = 0;
                        if (v > 255) v = 255;
                        c |= (uint32_t)v << (16 - 8 * k);
                    }
                    out[y * width + x] = c;
                }
            return rows;
        }

        // Straight to the framebuffer, centred: only where nothing else draws
        // over it (no desktop). On the desktop `logo32` opens a window instead.
        void PrintLogoFramebuffer32() {
            if (!kos::gfx::IsAvailable()) {
                PrintLogoBlockArt();
                return;
            }
            uint32_t w = 0, h = 0;
            const uint32_t* px = LogoImage(w, h);
            const auto& fb = kos::gfx::GetInfo();
            const uint32_t x0 = fb.width > w ? (fb.width - w) / 2 : 0;
            const uint32_t y0 = fb.height > h ? (fb.height - h) / 2 : 0;
            for (uint32_t y = 0; y < h && y0 + y < fb.height; ++y)
                for (uint32_t x = 0; x < w && x0 + x < fb.width; ++x)
                    kos::gfx::PutPixel32(x0 + x, y0 + y, px[y * w + x]);
        }
    }
}