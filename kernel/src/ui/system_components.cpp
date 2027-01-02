#include <console/threaded_shell.hpp>
#include <services/window_manager.hpp>
#include <ui/kcc_project.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <ui/system_components.hpp>
#include <ui/ide_component.hpp>
#include <ui/file_browser_names.hpp>
#include <services/user_home_path.hpp>
#include <services/user_service.hpp>
#include <lib/cert_store_syscall.hpp>
#include <lib/sysapi.hpp>
#include <memory/heap.hpp>
#ifdef KOS_VFAT_READ_TEST
#include "vfat_explorer_probe.hpp"
#endif
#include <input/event_queue.hpp>
#include <ui/framework.hpp>
#include <ui/process_viewer.hpp>
#include <fs/filesystem.hpp>
#include <graphics/compositor.hpp>
#include <graphics/font8x8_basic.hpp>
#include <lib/stdio.hpp>
#include <process/scheduler.hpp>
#include <drivers/mouse/mouse_stats.hpp>
#include <drivers/ps2/ps2.hpp>
#include <drivers/gpu/vmsvga.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <drivers/audio/hda/hda_driver.hpp>
#include <audio/audio_kernel.hpp>
#include <ui/input.hpp>
#include <kernel/globals.hpp>
#include <services/service_manager.hpp>
#include <ui/theme.hpp>
#include <ui/desktop_icons.hpp>
#include <kernel/time_zone_config.hpp>
#include <services/network_manager.hpp>
#include <net/netstack.hpp>
#include <net/interface.hpp>
#include <net/nic.hpp>
#include <hwinfo/inventory_store.hpp>
#include <ui/clipboard.hpp>

namespace kos { namespace ui {

static void DrawGlyphScaled(uint32_t x, uint32_t y, const uint8_t* glyph,
                            uint32_t fg, uint32_t shadow, uint32_t scale) {
    if (scale == 0) scale = 1;
    for (uint32_t row = 0; row < 8u; ++row) {
        uint8_t bits = glyph[row];
        for (uint32_t col = 0; col < 8u; ++col) {
            if (bits & (1u << col)) {
                uint32_t px = x + col * scale;
                uint32_t py = y + row * scale;
                if (shadow) kos::gfx::Compositor::FillRect(px + 1, py + 1, scale, scale, shadow);
                kos::gfx::Compositor::FillRect(px, py, scale, scale, fg);
            }
        }
    }
}

static char SanitizeGlyphChar(char c) {
    return (c >= 32 && c <= 127) ? c : '?';
}

static void DrawGlyph8x8Shadowed(uint32_t x, uint32_t y, const uint8_t* glyph,
                                 uint32_t fg, uint32_t shadow) {
    if (shadow) kos::gfx::Compositor::DrawGlyph8x8(x + 1u, y + 1u, glyph, shadow, 0);
    kos::gfx::Compositor::DrawGlyph8x8(x, y, glyph, fg, 0);
}

static void DrawText8x8Shadowed(uint32_t x, uint32_t y, const char* text,
                                uint32_t fg, uint32_t shadow) {
    if (!text) return;
    for (uint32_t i = 0; text[i]; ++i) {
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[SanitizeGlyphChar(text[i]) - 32];
        DrawGlyph8x8Shadowed(x + i * 8u, y, glyph, fg, shadow);
    }
}

static void DrawText8x8ShadowedN(uint32_t x, uint32_t y, const char* text,
                                 uint32_t maxChars, uint32_t fg, uint32_t shadow) {
    if (!text) return;
    for (uint32_t i = 0; text[i] && i < maxChars; ++i) {
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[SanitizeGlyphChar(text[i]) - 32];
        DrawGlyph8x8Shadowed(x + i * 8u, y, glyph, fg, shadow);
    }
}

static void DrawFrameRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t hi, uint32_t lo) {
    if (w == 0u || h == 0u) return;
    kos::gfx::Compositor::FillRect(x, y, w, 1u, hi);
    kos::gfx::Compositor::FillRect(x, y + h - 1u, w, 1u, lo);
    kos::gfx::Compositor::FillRect(x, y, 1u, h, hi);
    kos::gfx::Compositor::FillRect(x + w - 1u, y, 1u, h, lo);
}

static void BufPutChar(char* out, uint32_t outSize, uint32_t& p, char c) {
    if (p + 1u >= outSize) return;
    out[p++] = c;
}

static void BufPutStr(char* out, uint32_t outSize, uint32_t& p, const char* s) {
    if (!s) return;
    while (*s) {
        if (p + 1u >= outSize) break;
        out[p++] = *s++;
    }
}

static void BufPutDec(char* out, uint32_t outSize, uint32_t& p, uint32_t v) {
    char rev[12];
    uint32_t ri = 0;
    if (v == 0u) rev[ri++] = '0';
    while (v && ri < sizeof(rev)) {
        rev[ri++] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    }
    while (ri) BufPutChar(out, outSize, p, rev[--ri]);
}

static void BufTerminate(char* out, uint32_t outSize, uint32_t p) {
    if (outSize == 0u) return;
    out[(p < outSize) ? p : (outSize - 1u)] = 0;
}

static void BufPutDec2(char* out, uint32_t outSize, uint32_t& p, uint32_t v) {
    BufPutChar(out, outSize, p, static_cast<char>('0' + ((v / 10u) % 10u)));
    BufPutChar(out, outSize, p, static_cast<char>('0' + (v % 10u)));
}

static void BufPutDec4(char* out, uint32_t outSize, uint32_t& p, uint32_t v) {
    BufPutChar(out, outSize, p, static_cast<char>('0' + ((v / 1000u) % 10u)));
    BufPutChar(out, outSize, p, static_cast<char>('0' + ((v / 100u) % 10u)));
    BufPutChar(out, outSize, p, static_cast<char>('0' + ((v / 10u) % 10u)));
    BufPutChar(out, outSize, p, static_cast<char>('0' + (v % 10u)));
}

// ============================================================================
// Clock Component
// ============================================================================

void ClockComponent::Render() {
    const uint32_t wid = GetWindowId();
    if (!wid) return;

    kos::gfx::WindowDesc d;
    if (!kos::ui::GetWindowDesc(wid, d)) return;

    // Local time in the chosen zone (Date and Time; UTC by default)
    const kos::kernel::tz::Local now = kos::kernel::tz::Now();
    const uint16_t year = now.time.year;
    const uint8_t month = now.time.month, day = now.time.day, hour = now.time.hour, minute = now.time.minute, second = now.time.second;

    const char sep = ((second & 1u) == 0u) ? ':' : ' ';
    char timeBuf[12]; uint32_t tp = 0;
    BufPutDec2(timeBuf, sizeof(timeBuf), tp, hour); BufPutChar(timeBuf, sizeof(timeBuf), tp, sep);
    BufPutDec2(timeBuf, sizeof(timeBuf), tp, minute); BufPutChar(timeBuf, sizeof(timeBuf), tp, sep);
    BufPutDec2(timeBuf, sizeof(timeBuf), tp, second); BufTerminate(timeBuf, sizeof(timeBuf), tp);

    char dateBuf[16]; uint32_t dp = 0;
    BufPutDec4(dateBuf, sizeof(dateBuf), dp, year); BufPutChar(dateBuf, sizeof(dateBuf), dp, '-');
    BufPutDec2(dateBuf, sizeof(dateBuf), dp, month); BufPutChar(dateBuf, sizeof(dateBuf), dp, '-');
    BufPutDec2(dateBuf, sizeof(dateBuf), dp, day); BufTerminate(dateBuf, sizeof(dateBuf), dp);

    constexpr uint32_t kPhosphor       = theme::kTextPrimary;
    constexpr uint32_t kPhosphorDim    = theme::kTextSecondary;
    constexpr uint32_t kPhosphorShadow = 0xFF0A0E15u;
    constexpr uint32_t kBgA = theme::kSurface;
    constexpr uint32_t kBorderTop = theme::kBorderStrong;
    constexpr uint32_t kBorderBot = theme::kBorder;

    uint32_t cx = d.x + 1, cy = d.y + 1;
    uint32_t cw = d.w > 2 ? d.w - 2 : d.w;
    uint32_t ch = d.h > 2 ? d.h - 2 : d.h;

    kos::gfx::Compositor::FillRect(cx, cy, cw, ch, kBgA);
    DrawFrameRect(cx, cy, cw, ch, kBorderTop, kBorderBot);

    // Time and date centered in the tile, as large as it allows
    const uint32_t dateScale = cw >= 176u ? 2u : 1u;
    const uint32_t timeScale = cw >= 272u ? 4u : cw >= 208u ? 3u : 2u;
    const uint32_t kGlyphW2 = 8u * timeScale;
    const uint32_t textH = 8u * (timeScale + dateScale) + 12u;
    const uint32_t padY = ch > textH ? (ch - textH) / 2u : 0u;
    uint32_t timeLen = static_cast<uint32_t>(tp);
    uint32_t timeRowW = timeLen * kGlyphW2;
    uint32_t timeX = (cw > timeRowW) ? cx + (cw - timeRowW) / 2u : cx + 4u;
    uint32_t timeY = cy + padY;
    for (uint32_t i = 0; i < timeLen; ++i) {
        char c = timeBuf[i];
        if (c < 32 || c > 127) c = '?';
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[c - 32];
        DrawGlyphScaled(timeX + i * kGlyphW2, timeY, glyph, kPhosphor, kPhosphorShadow, timeScale);
    }

    uint32_t dateLen = static_cast<uint32_t>(dp);
    uint32_t dateRowW = dateLen * 8u * dateScale;
    uint32_t dateX = (cw > dateRowW) ? cx + (cw - dateRowW) / 2u : cx + 4u;
    uint32_t dateY = timeY + timeScale * 8u + 12u;
    for (uint32_t i = 0; i < dateLen; ++i) {
        DrawGlyphScaled(dateX + i * 8u * dateScale, dateY, kos::gfx::kFont8x8Basic[SanitizeGlyphChar(dateBuf[i]) - 32],
                        kPhosphorDim, kPhosphorShadow, dateScale);
    }
}

bool ClockComponent::OnInputEvent(const input::InputEvent& event) {
    // Clock is read-only, doesn't handle input
    return false;
}

// ============================================================================
// SystemHUD Component
// ============================================================================

void SystemHudComponent::Render() {
    const uint32_t wid = GetWindowId();
    if (!wid) return;

    kos::gfx::WindowDesc d;
    if (!kos::ui::GetWindowDesc(wid, d)) return;

    constexpr uint32_t kGreen    = theme::kOk;
    constexpr uint32_t kYellow   = theme::kWarn;
    constexpr uint32_t kRed      = theme::kDanger;
    constexpr uint32_t kFgDim    = theme::kTextMuted;
    constexpr uint32_t kShadow   = 0;
    constexpr uint32_t kBgA      = theme::kSurface;
    constexpr uint32_t kBorderHi = theme::kBorderStrong;
    constexpr uint32_t kBorderLo = theme::kBorder;
    constexpr uint32_t kBarBg    = 0xFF0E131Bu;

    uint32_t cx = d.x + 1, cy = d.y + 1;
    uint32_t cw = d.w > 2 ? d.w - 2 : d.w;
    uint32_t ch = d.h > 2 ? d.h - 2 : d.h;

    kos::gfx::Compositor::FillRect(cx, cy, cw, ch, kBgA);
    DrawFrameRect(cx, cy, cw, ch, kBorderHi, kBorderLo);

    using kos::drivers::gpu::virtio_gpu::VirtioGpuDriver;
    const bool gpu = VirtioGpuDriver::Passed3d();

    bool doSample = false;
    uint32_t nowMs = kos::services::ServiceManager::UptimeMs();
    if (nowMs != 0u) {
        if (last_sample_ms_ == 0u || (nowMs - last_sample_ms_) >= 250u) {
            doSample = true;
            last_sample_ms_ = nowMs;
        }
    } else {
        // Fallback cadence before uptime is available: ~30Hz / 8 ≈ 266ms.
        if (++sample_fallback_div_ >= 8u) {
            sample_fallback_div_ = 0u;
            doSample = true;
        }
    }

    if (doSample) {
        // Busy share of all CPUs: each one counts its timer ticks as busy or idle.
        uint32_t totalRuntime = 0;
        uint32_t idleRuntime = 0;
        {
            namespace smp = kos::arch::x86::smp;
            const uint32_t n = smp::OnlineCount();
            for (uint32_t i = 0; i < n; ++i) {
                totalRuntime += smp::g_cpus[i].busy_ticks + smp::g_cpus[i].idle_ticks;
                idleRuntime += smp::g_cpus[i].idle_ticks;
            }
        }

        // Per-core load over the same interval.
        {
            namespace smp = kos::arch::x86::smp;
            uint32_t n = smp::OnlineCount();
            if (n > SystemHudComponent::kMaxCores) n = SystemHudComponent::kMaxCores;
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t b = smp::g_cpus[i].busy_ticks, id = smp::g_cpus[i].idle_ticks;
                const uint32_t db = b - prev_core_busy_[i], di = id - prev_core_idle_[i];
                prev_core_busy_[i] = b; prev_core_idle_[i] = id;
                if (db + di) core_pct_[i] = static_cast<uint8_t>((db * 100u) / (db + di));
                core_history_[i][core_history_head_] = core_pct_[i];
            }
            core_history_head_ = (core_history_head_ + 1u) % SystemHudComponent::kCoreHistoryLen;
        }

        uint32_t dTotal = totalRuntime - prev_total_runtime_;
        uint32_t dIdle = idleRuntime - prev_idle_runtime_;
        if (dTotal > 0) {
            uint32_t busy = (dIdle <= dTotal) ? (dTotal - dIdle) : 0u;
            uint32_t pct = (busy * 100u) / dTotal;
            if (pct > 100u) pct = 100u;
            last_cpu_pct_ = static_cast<uint8_t>(pct);
        }
        prev_total_runtime_ = totalRuntime;
        prev_idle_runtime_ = idleRuntime;

        uint32_t totalFrames = 0;
        uint32_t freeFrames = 0;
        uint32_t heapSize = last_heap_size_;
        uint32_t heapUsed = last_heap_used_;
        if (kos::sys::table()) {
            if (kos::sys::table()->get_total_frames) totalFrames = kos::sys::table()->get_total_frames();
            if (kos::sys::table()->get_free_frames) freeFrames = kos::sys::table()->get_free_frames();
            if (kos::sys::table()->get_heap_size) heapSize = kos::sys::table()->get_heap_size();
            if (kos::sys::table()->get_heap_used) heapUsed = kos::sys::table()->get_heap_used();
        }
        uint32_t usedFrames = (totalFrames >= freeFrames) ? (totalFrames - freeFrames) : 0u;
        uint32_t memPct = (totalFrames > 0) ? ((usedFrames * 100u) / totalFrames) : 0u;
        if (memPct > 100u) memPct = 100u;
        last_mem_pct_ = static_cast<uint8_t>(memPct);
        last_heap_used_ = heapUsed;
        last_heap_size_ = heapSize;

        uint8_t batPct = 0;
        int32_t batRaw = kos::sys::get_battery_percent();
        bool hasBatterySample = (batRaw >= 0 && batRaw <= 100);
        if (hasBatterySample) {
            batPct = static_cast<uint8_t>(batRaw);
            last_bat_pct_ = static_cast<int16_t>(batPct);
        } else if (last_bat_pct_ >= 0 && last_bat_pct_ <= 100) {
            batPct = static_cast<uint8_t>(last_bat_pct_);
            hasBatterySample = true;
        }

        if (gpu) {
            const uint32_t busy = VirtioGpuDriver::BusyUs();
            const uint32_t now = static_cast<uint32_t>(kos::net::stack::NowUs());
            const uint32_t wall = now - prev_gpu_sample_us_;
            if (prev_gpu_sample_us_ != 0u && wall >= 100u) {
                uint32_t pct = (busy - prev_gpu_busy_us_) / (wall / 100u);
                last_gpu_pct_ = static_cast<uint8_t>(pct > 100u ? 100u : pct);
            }
            prev_gpu_busy_us_ = busy;
            prev_gpu_sample_us_ = now;
            const kos::drivers::gpu::virtio_gpu::HostMemory m = VirtioGpuDriver::Memory();
            const uint32_t totalMiB = m.total_kib / 1024u, freeMiB = m.free_kib / 1024u;
            const uint32_t unknown = kos::drivers::gpu::virtio_gpu::kMemoryUnknown;
            last_vram_pct_ = (m.total_kib == unknown || m.free_kib == unknown || totalMiB == 0u || freeMiB > totalMiB)
                ? -1 : static_cast<int16_t>((totalMiB - freeMiB) * 100u / totalMiB);
            gpu_history_[history_head_] = last_gpu_pct_;
            vram_history_[history_head_] = last_vram_pct_ < 0 ? 0u : static_cast<uint8_t>(last_vram_pct_);
        }
        cpu_history_[history_head_] = last_cpu_pct_;
        mem_history_[history_head_] = last_mem_pct_;
        bat_history_[history_head_] = hasBatterySample ? batPct : 0u;
        history_head_ = (history_head_ + 1u) % SystemHudComponent::kHistoryLen;
    }

    auto colorByLoad = [&](uint32_t pct) -> uint32_t {
        if (pct >= 80u) return kRed;
        if (pct >= 50u) return kYellow;
        return kGreen;
    };

    uint8_t batPct = 0;
    bool hasBattery = (last_bat_pct_ >= 0 && last_bat_pct_ <= 100);
    if (hasBattery) batPct = static_cast<uint8_t>(last_bat_pct_);

    auto drawHistoryBar = [&](uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                              const uint8_t* history, uint32_t history_len,
                              uint32_t history_head, uint32_t fg, bool enabled) {
        if (w < 2u || h < 2u || !history || history_len == 0u) return;
        kos::gfx::Compositor::FillRect(x, y, w, h, kBarBg);
        DrawFrameRect(x, y, w, h, kBorderLo, kBorderLo);

        if (!enabled || w <= 2u || h <= 2u) return;

        uint32_t innerW = w - 2u;
        uint32_t innerH = h - 2u;
        for (uint32_t col = 0; col < innerW; ++col) {
            uint32_t sampleBack = ((innerW - 1u - col) * history_len) / innerW;
            uint32_t idx = (history_head + history_len - 1u - sampleBack) % history_len;
            uint32_t pct = history[idx];
            if (pct > 100u) pct = 100u;
            uint32_t colH = (pct * innerH) / 100u;
            if (colH == 0u && pct > 0u) colH = 1u;
            if (colH > 0u) {
                kos::gfx::Compositor::FillRect(x + 1u + col,
                                               y + 1u + (innerH - colH),
                                               1u,
                                               colH,
                                               fg);
            }
        }
    };

    char line1[40]; uint32_t p1 = 0;
    BufPutStr(line1, sizeof(line1), p1, "CPU: ");
    BufPutDec(line1, sizeof(line1), p1, last_cpu_pct_);
    BufPutChar(line1, sizeof(line1), p1, '%');
    BufTerminate(line1, sizeof(line1), p1);

    char line2[64]; uint32_t p2 = 0;
    BufPutStr(line2, sizeof(line2), p2, "MEM: ");
    BufPutDec(line2, sizeof(line2), p2, last_mem_pct_);
    BufPutChar(line2, sizeof(line2), p2, '%');
    BufTerminate(line2, sizeof(line2), p2);

    char line3[24]; uint32_t p3 = 0;
    BufPutStr(line3, sizeof(line3), p3, "BAT: ");
    if (hasBattery) {
        BufPutDec(line3, sizeof(line3), p3, batPct);
        BufPutChar(line3, sizeof(line3), p3, '%');
    } else {
        BufPutStr(line3, sizeof(line3), p3, "A/C");
    }
    BufTerminate(line3, sizeof(line3), p3);

    // The rows share the height the core meters leave; 12 pixels each at least.
    namespace smp = kos::arch::x86::smp;
    uint32_t cores = smp::OnlineCount();
    if (cores > SystemHudComponent::kMaxCores) cores = SystemHudComponent::kMaxCores;
    const uint32_t cols = (cores <= 8u) ? 2u : 4u;
    const uint32_t coresH = cores > 1u ? 8u + ((cores + cols - 1u) / cols) * 10u : 6u;
    const uint32_t rows = gpu ? 5u : 3u;
    uint32_t pitch = ch > coresH ? (ch - coresH) / rows : 12u;
    if (pitch < 12u) pitch = 12u;
    const uint32_t textDy = (pitch - 12u) / 2u;
    const uint32_t meterH = pitch - 6u;
    const uint32_t meterW = cw > 96u ? cw - 82u : 14u;

    uint32_t tx = cx + 4u;
    uint32_t cpuColor = colorByLoad(last_cpu_pct_);
    uint32_t memColor = colorByLoad(last_mem_pct_);
    uint32_t batColor = hasBattery ? colorByLoad(batPct) : kFgDim;

    DrawText8x8Shadowed(tx, cy + 2u + textDy, line1, cpuColor, kShadow);
    drawHistoryBar(tx + 72u, cy + 3u, meterW, meterH,
                   cpu_history_, SystemHudComponent::kHistoryLen,
                   history_head_, cpuColor, true);

    DrawText8x8Shadowed(tx, cy + 2u + pitch + textDy, line2, memColor, kShadow);
    drawHistoryBar(tx + 72u, cy + 3u + pitch, meterW, meterH,
                   mem_history_, SystemHudComponent::kHistoryLen,
                   history_head_, memColor, true);

    uint32_t batY = cy + 2u + 2u * pitch;
    if (gpu) {
        char line[24]; uint32_t p = 0;
        BufPutStr(line, sizeof(line), p, "GPU: ");
        BufPutDec(line, sizeof(line), p, last_gpu_pct_);
        BufPutChar(line, sizeof(line), p, '%');
        BufTerminate(line, sizeof(line), p);
        const uint32_t gpuColor = colorByLoad(last_gpu_pct_);
        DrawText8x8Shadowed(tx, batY + textDy, line, gpuColor, kShadow);
        drawHistoryBar(tx + 72u, batY + 1u, meterW, meterH,
                       gpu_history_, SystemHudComponent::kHistoryLen,
                       history_head_, gpuColor, true);
        batY += pitch;

        const bool known = last_vram_pct_ >= 0;
        const uint32_t vram = known ? static_cast<uint32_t>(last_vram_pct_) : 0u;
        p = 0;
        BufPutStr(line, sizeof(line), p, vram < 100u ? "VRAM: " : "VRAM:");   // 9 characters at most
        if (known) {
            BufPutDec(line, sizeof(line), p, vram);
            BufPutChar(line, sizeof(line), p, '%');
        } else {
            BufPutStr(line, sizeof(line), p, "N/A");
        }
        BufTerminate(line, sizeof(line), p);
        const uint32_t vramColor = known ? colorByLoad(vram) : kFgDim;
        DrawText8x8Shadowed(tx, batY + textDy, line, vramColor, kShadow);
        drawHistoryBar(tx + 72u, batY + 1u, meterW, meterH,
                       vram_history_, SystemHudComponent::kHistoryLen,
                       history_head_, vramColor, known);
        batY += pitch;
    }

    DrawText8x8Shadowed(tx, batY + textDy, line3, batColor, kShadow);
    drawHistoryBar(tx + 72u, batY + 1u, meterW, meterH,
                   bat_history_, SystemHudComponent::kHistoryLen,
                   history_head_, batColor, hasBattery);

    // One meter per core: "N pct% [history]", 2 per row (4 per row past 8
    // cores, without the percentage).
    if (cores > 1u) {
        const uint32_t sepY = batY + pitch - 1u;
        kos::gfx::Compositor::FillRect(tx, sepY, (cw > 8u ? cw - 8u : cw), 1u, kBorderLo);
        const uint32_t colW = (cw - 8u) / cols;
        for (uint32_t i = 0; i < cores; ++i) {
            const uint32_t x = tx + (i % cols) * colW;
            const uint32_t y = sepY + 3u + (i / cols) * 10u;
            const uint32_t pct = core_pct_[i];
            const uint32_t col = colorByLoad(pct);
            char lbl[8]; uint32_t pl = 0;
            if (i >= 10u) BufPutChar(lbl, sizeof(lbl), pl, static_cast<char>('0' + i / 10u));
            BufPutChar(lbl, sizeof(lbl), pl, static_cast<char>('0' + i % 10u));
            BufTerminate(lbl, sizeof(lbl), pl);
            DrawText8x8Shadowed(x, y, lbl, kFgDim, kShadow);
            const uint32_t barX = x + 18u;
            uint32_t barW;
            if (cols == 2u) {
                char pc[8]; uint32_t pp = 0;
                if (pct < 100u) BufPutChar(pc, sizeof(pc), pp, ' ');
                if (pct < 10u) BufPutChar(pc, sizeof(pc), pp, ' ');
                BufPutDec(pc, sizeof(pc), pp, pct);
                BufPutChar(pc, sizeof(pc), pp, '%');
                BufTerminate(pc, sizeof(pc), pp);
                DrawText8x8Shadowed(barX, y, pc, col, kShadow);
                barW = colW > 18u + 36u + 6u ? colW - 18u - 36u - 6u : 4u;
                drawHistoryBar(barX + 36u, y + 1u, barW, 6u,
                               core_history_[i], SystemHudComponent::kCoreHistoryLen,
                               core_history_head_, col, true);
            } else {
                barW = colW > 18u + 4u ? colW - 18u - 4u : 4u;
                drawHistoryBar(barX, y + 1u, barW, 6u,
                               core_history_[i], SystemHudComponent::kCoreHistoryLen,
                               core_history_head_, col, true);
            }
        }
    }
}

uint32_t SystemHudComponent::HeightFor(uint32_t cpus, bool gpu) {
    const uint32_t gpuH = gpu ? 24u : 0u;
    if (cpus > kMaxCores) cpus = kMaxCores;
    if (cpus <= 1u) return 44u + gpuH;
    const uint32_t cols = (cpus <= 8u) ? 2u : 4u;
    const uint32_t rows = (cpus + cols - 1u) / cols;
    return 40u + gpuH + 4u + rows * 10u + 2u;
}

bool SystemHudComponent::OnInputEvent(const input::InputEvent& event) {
    // SystemHUD is read-only, doesn't handle input
    return false;
}

// ---------------------------------------------------------------------------
// NetworkHudComponent
// ---------------------------------------------------------------------------

// Prefix length of a dotted mask ("255.255.255.0" -> 24); -1 if unparsable.
static int32_t NetMaskPrefix(const char* mask) {
    if (!mask || !mask[0]) return -1;
    uint32_t value = 0, octet = 0, parts = 0;
    bool digit = false;
    for (const char* p = mask; ; ++p) {
        if (*p >= '0' && *p <= '9') {
            octet = octet * 10u + (uint32_t)(*p - '0');
            if (octet > 255u) return -1;
            digit = true;
        } else if (*p == '.' || *p == 0) {
            if (!digit) return -1;
            value = (value << 8) | octet;
            octet = 0; digit = false; ++parts;
            if (*p == 0) break;
        } else {
            return -1;
        }
    }
    if (parts != 4) return -1;
    int32_t bits = 0;
    while (bits < 32 && (value & (0x80000000u >> bits))) ++bits;
    return bits;
}

void NetworkHudComponent::Render() {
    const uint32_t wid = GetWindowId();
    if (!wid) return;
    kos::gfx::WindowDesc d;
    if (!kos::ui::GetWindowDesc(wid, d)) return;

    const uint32_t cx = d.x + 1, cy = d.y + 1;
    const uint32_t cw = d.w > 2 ? d.w - 2 : d.w;
    const uint32_t ch = d.h > 2 ? d.h - 2 : d.h;
    kos::gfx::Compositor::FillRect(cx, cy, cw, ch, theme::kSurface);
    DrawFrameRect(cx, cy, cw, ch, theme::kBorderStrong, theme::kBorder);

    // Gather state: the network service (config), the interface record and the NIC.
    const kos::services::NetConfig* cfg = kos::services::NetworkManagerService::ActiveConfig();
    const kos::net::iface::Interface& ifc = kos::net::iface::GetInterface();
    uint8_t mac[6] = {0, 0, 0, 0, 0, 0};
    const bool hasNic = kos_nic_get_mac(mac);
    const bool configured = cfg && cfg->ip[0];
    const bool up = hasNic && configured && ifc.up;

    const char* ifname = ifc.name[0] ? ifc.name : ((cfg && cfg->ifname[0]) ? cfg->ifname : "eth0");

    // Line 1: NET <if>  UP/DOWN  <MODE>
    char name[16]; uint32_t pn = 0;
    BufPutStr(name, sizeof(name), pn, "NET ");
    BufPutStr(name, sizeof(name), pn, ifname);
    BufTerminate(name, sizeof(name), pn);

    const char* status = !hasNic ? "NO NIC" : (up ? "UP" : "DOWN");
    const uint32_t statusColor = up ? theme::kOk : theme::kDanger;

    char mode[12]; uint32_t pm = 0;
    if (configured && cfg->mode[0]) {
        for (uint32_t i = 0; cfg->mode[i] && pm + 1 < sizeof(mode); ++i) {
            char c = cfg->mode[i];
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            BufPutChar(mode, sizeof(mode), pm, c);
        }
    }
    BufTerminate(mode, sizeof(mode), pm);

    // Line 2/3 values
    char ip[24]; uint32_t pi = 0;
    if (configured) {
        BufPutStr(ip, sizeof(ip), pi, cfg->ip);
        int32_t prefix = NetMaskPrefix(cfg->mask);
        if (prefix >= 0) {
            BufPutChar(ip, sizeof(ip), pi, '/');
            BufPutDec(ip, sizeof(ip), pi, (uint32_t)prefix);
        }
    } else {
        BufPutStr(ip, sizeof(ip), pi, "not configured");
    }
    BufTerminate(ip, sizeof(ip), pi);

    char macs[18] = "-", original_text[18] = "-";
    uint8_t original[6];
    if (hasNic) kos_nic_format_mac(mac, macs);
    if (kos_nic_get_original_mac(original)) kos_nic_format_mac(original, original_text);

    const char* gw  = (configured && cfg->gw[0])  ? cfg->gw  : "-";
    const char* dns = (configured && cfg->dns[0]) ? cfg->dns : "-";

    // Layout: one label/value column, 8 rows spread over the tile's height.
    const uint32_t label = theme::kTextMuted;
    const uint32_t value = theme::kTextPrimary;
    const uint32_t x0 = cx + 6u;
    const uint32_t x0v = x0 + 4u * 8u;
    uint32_t pitch = ch > 4u ? (ch - 4u) / 8u : 12u;
    if (pitch < 10u) pitch = 10u;
    const uint32_t y0 = cy + 2u + (pitch - 8u) / 2u;
    auto row = [&](uint32_t n, const char* name_, const char* text, uint32_t color) {
        DrawText8x8Shadowed(x0, y0 + n * pitch, name_, label, 0);
        DrawText8x8Shadowed(x0v, y0 + n * pitch, text, color, 0);
    };

    uint32_t nameLen = 0; while (name[nameLen]) ++nameLen;
    DrawText8x8Shadowed(x0, y0, name, theme::kAccentHover, 0);
    uint32_t sx = x0 + (nameLen + 2u) * 8u;
    // Status dot + text
    kos::gfx::Compositor::FillRect(sx, y0 + 1u, 6u, 6u, statusColor);
    DrawText8x8Shadowed(sx + 10u, y0, status, statusColor, 0);
    if (mode[0]) {
        uint32_t statusLen = 0; while (status[statusLen]) ++statusLen;
        DrawText8x8Shadowed(sx + 10u + (statusLen + 2u) * 8u, y0, mode, label, 0);
    }

    row(1u, "IP", ip, configured ? value : label);
    row(2u, "GW", gw, value);
    row(3u, "DNS", dns, value);
    row(4u, "ACT", macs, hasNic ? theme::kAccentHover : label);
    row(5u, "ORG", original_text, hasNic ? 0xFFF9C76Bu : label);

    // Last two rows: what the Internet sees (public address, provider).
    kos::services::PublicNetInfo pub;
    const bool havePub = up && kos::services::NetworkManagerService::PublicInfo(pub);
    char pubs[24]; uint32_t pp = 0;
    char asn[16];  uint32_t pa = 0;
    char isp[64];  uint32_t ps = 0;
    if (havePub && pub.state == 1) {
        char t[16];
        kos::net::stack::FormatIp(pub.ip, t);
        BufPutStr(pubs, sizeof(pubs), pp, t);
        if (pub.asn) {
            BufPutStr(asn, sizeof(asn), pa, "AS");
            BufPutDec(asn, sizeof(asn), pa, pub.asn);
            if (pub.cc[0]) { BufPutChar(asn, sizeof(asn), pa, ' '); BufPutStr(asn, sizeof(asn), pa, pub.cc); }
        }
        BufPutStr(isp, sizeof(isp), ps, pub.isp[0] ? pub.isp : "-");
    } else {
        const char* msg = !up ? "-" : (havePub && pub.state == 2) ? "unavailable" : "looking up...";
        BufPutStr(pubs, sizeof(pubs), pp, msg);
        BufPutStr(isp, sizeof(isp), ps, "-");
    }
    BufTerminate(pubs, sizeof(pubs), pp);
    BufTerminate(asn, sizeof(asn), pa);
    // Fit the provider name to the widget width.
    const uint32_t maxChars = (cw > (x0v - cx) + 6u) ? (cw - (x0v - cx) - 6u) / 8u : 0u;
    if (ps > maxChars && maxChars > 3u) { ps = maxChars - 2u; BufPutStr(isp, sizeof(isp), ps, ".."); }
    BufTerminate(isp, sizeof(isp), ps);

    const bool known = havePub && pub.state == 1;
    row(6u, "PUB", pubs, known ? value : label);
    if (asn[0]) DrawText8x8Shadowed(x0v + (pp + 1u) * 8u, y0 + 6u * pitch, asn, label, 0);
    row(7u, "ISP", isp, known ? theme::kAccentHover : label);
}

bool NetworkHudComponent::OnInputEvent(const input::InputEvent& event) {
    (void)event;
    return false; // read-only widget
}

// ============================================================================
// HardwareInfo Component
// ============================================================================

const char* HardwareInfoComponent::kTabTitles[kHwTabs] = {
    "Overview", "Hardware", "CPU", "Graphics", "Memory", "Storage", "Network", "Audio", "PCI", "Controllers"
};

static void HwBufPutHexFixed(char* out, uint32_t outSize, uint32_t& p, uint32_t v, uint32_t digits) {
    static const char* kHex = "0123456789ABCDEF";
    if (digits == 0u) return;
    for (int32_t i = static_cast<int32_t>(digits) - 1; i >= 0; --i) {
        uint32_t shift = static_cast<uint32_t>(i) * 4u;
        BufPutChar(out, outSize, p, kHex[(v >> shift) & 0xFu]);
    }
}

static void HwBufPadTo(char* out, uint32_t outSize, uint32_t& p, uint32_t col) {
    while (p < col) BufPutChar(out, outSize, p, ' ');
}

uint32_t HardwareInfoComponent::PciCfgRead(uint8_t bus, uint8_t device, uint8_t function, uint8_t offset) const {
    return kos::sys::pci_cfg_read(bus, device, function, offset);
}

void HardwareInfoComponent::AppendLine(const char* line) {
    if (line_count_ >= 24u || line == nullptr) return;
    char* dst = lines_[line_count_++];
    uint32_t i = 0;
    while (line[i] && i < 111u) { dst[i] = line[i]; ++i; }
    dst[i] = 0;
}

void HardwareInfoComponent::AppendKV(const char* key, const char* value) {
    if (!key) key = "";
    if (!value) value = "-";
    char line[112];
    kos::sys::snprintf(line, sizeof(line), "%s\t%s", key, value);
    AppendLine(line);
}

void HardwareInfoComponent::FormatPciLocation(char* out, uint32_t outSize, uint8_t bus, uint8_t dev, uint8_t fn) const {
    uint32_t p = 0;
    HwBufPutHexFixed(out, outSize, p, bus, 2);
    BufPutChar(out, outSize, p, ':');
    HwBufPutHexFixed(out, outSize, p, dev, 2);
    BufPutChar(out, outSize, p, '.');
    BufPutDec(out, outSize, p, fn);
    if (outSize) out[p < outSize ? p : outSize - 1u] = 0;
}

void HardwareInfoComponent::FormatPciId(char* out, uint32_t outSize, uint16_t vendor, uint16_t device) const {
    uint32_t p = 0;
    HwBufPutHexFixed(out, outSize, p, vendor, 4);
    BufPutChar(out, outSize, p, ':');
    HwBufPutHexFixed(out, outSize, p, device, 4);
    if (outSize) out[p < outSize ? p : outSize - 1u] = 0;
}

void HardwareInfoComponent::FormatPciSummary(char* out, uint32_t outSize, const char* vendorName,
                                             uint8_t bus, uint8_t dev, uint8_t fn,
                                             uint16_t vendor, uint16_t device) const {
    uint32_t p = 0;
    BufPutStr(out, outSize, p, vendorName);
    BufPutStr(out, outSize, p, " | pci ");
    HwBufPutHexFixed(out, outSize, p, bus, 2);
    BufPutChar(out, outSize, p, ':');
    HwBufPutHexFixed(out, outSize, p, dev, 2);
    BufPutChar(out, outSize, p, '.');
    BufPutDec(out, outSize, p, fn);
    BufPutStr(out, outSize, p, " | ");
    HwBufPutHexFixed(out, outSize, p, vendor, 4);
    BufPutChar(out, outSize, p, ':');
    HwBufPutHexFixed(out, outSize, p, device, 4);
    if (outSize) out[p < outSize ? p : outSize - 1u] = 0;
}

void HardwareInfoComponent::FormatPciTableRow(char* out, uint32_t outSize, const PciListEntry& e) const {
    uint32_t p = 0;
    HwBufPutHexFixed(out, outSize, p, e.bus, 2);
    BufPutChar(out, outSize, p, ':');
    HwBufPutHexFixed(out, outSize, p, e.dev, 2);
    BufPutChar(out, outSize, p, '.');
    BufPutDec(out, outSize, p, e.fn);
    HwBufPadTo(out, outSize, p, 9u);
    HwBufPutHexFixed(out, outSize, p, e.vendor, 4);
    BufPutChar(out, outSize, p, ':');
    HwBufPutHexFixed(out, outSize, p, e.device, 4);
    HwBufPadTo(out, outSize, p, 19u);
    HwBufPutHexFixed(out, outSize, p, e.cls, 2);
    BufPutChar(out, outSize, p, '/');
    HwBufPutHexFixed(out, outSize, p, e.subclass, 2);
    HwBufPadTo(out, outSize, p, 25u);
    HwBufPutHexFixed(out, outSize, p, e.progIf, 2);
    HwBufPadTo(out, outSize, p, 30u);
    BufPutStr(out, outSize, p, PciVendorName(e.vendor, e.device));
    if (outSize) out[p < outSize ? p : outSize - 1u] = 0;
}

const char* HardwareInfoComponent::PciClassName(uint8_t cls, uint8_t subclass) const {
    if (cls == 0x01u) {
        if (subclass == 0x01u) return "IDE";
        if (subclass == 0x06u) return "SATA";
        if (subclass == 0x08u) return "NVMe";
        return "Storage";
    }
    if (cls == 0x02u) return "Network";
    if (cls == 0x03u) return "Display";
    if (cls == 0x04u) {
        if (subclass == 0x01u) return "Audio";      // legacy audio (AC'97...)
        if (subclass == 0x03u) return "HD Audio";
        return "Multimedia";
    }
    if (cls == 0x0Cu) return "SerialBus";
    return "Other";
}

const char* HardwareInfoComponent::PciVendorName(uint16_t vendor, uint16_t device) const {
    if (vendor == 0x8086u) {
        if (device == 0x100Eu) return "Intel e1000";
        if (device == 0x2668u) return "Intel HDA (ICH6)";
        if (device == 0x293Eu) return "Intel HDA (ICH9)";
        return "Intel";
    }
    if (vendor == 0x10ECu) {
        if (device == 0x8169u || device == 0x8168u) return "Realtek RTL816x";
        if (device == 0x8139u) return "Realtek RTL8139";
        if (device == 0xB822u || device == 0xB828u) return "Realtek RTL8822BE";
        return "Realtek";
    }
    if (vendor == 0x15ADu) return "VMware";
    if (vendor == 0x1234u) return "QEMU";
    if (vendor == 0x80EEu) return "VirtualBox";
    if (vendor == 0x1AF4u) return device == 0x1050u ? "VirtIO GPU" : "VirtIO";
    if (vendor == 0x10DEu) return "NVIDIA";
    if (vendor == 0x1002u) return "AMD";
    return "Unknown";
}

uint32_t HardwareInfoComponent::PciClassRowColor(uint8_t cls) const {
    switch (cls) {
        case 0x01: return 0xFFFFD27Au;
        case 0x02: return 0xFF8BF7B2u;
        case 0x03: return 0xFF8EC8FFu;
        case 0x04: return 0xFFF2B8FFu;
        case 0x0C: return 0xFF9EE5E7u;
        default:   return 0xFFEAF4FFu;
    }
}

void HardwareInfoComponent::ScanPciClass(uint8_t wantedClass, PciDeviceSummary& first, uint32_t& count) {
    first = {false, 0, 0, 0, 0, 0, 0};
    count = 0;
    for (uint8_t bus = 0; bus < 8; ++bus) {
        for (uint8_t dev = 0; dev < 32; ++dev) {
            uint8_t headerType = static_cast<uint8_t>(PciCfgRead(bus, dev, 0, 0x0E));
            uint8_t functions = (headerType & 0x80u) ? 8u : 1u;
            for (uint8_t fn = 0; fn < functions; ++fn) {
                uint16_t vendor = static_cast<uint16_t>(PciCfgRead(bus, dev, fn, 0x00));
                if (vendor == 0xFFFFu) { if (fn == 0u) break; continue; }
                uint8_t cls = static_cast<uint8_t>(PciCfgRead(bus, dev, fn, 0x0B));
                if (cls != wantedClass) continue;
                ++count;
                if (!first.valid) {
                    first.valid = true;
                    first.bus = bus;
                    first.dev = dev;
                    first.fn = fn;
                    first.vendor = vendor;
                    first.device = static_cast<uint16_t>(PciCfgRead(bus, dev, fn, 0x02));
                    first.subclass = static_cast<uint8_t>(PciCfgRead(bus, dev, fn, 0x0A));
                }
            }
        }
    }
}

void HardwareInfoComponent::ScanPciAllDevices() {
    pci_entry_count_ = 0;
    for (uint8_t bus = 0; bus < 8 && pci_entry_count_ < 96u; ++bus) {
        for (uint8_t dev = 0; dev < 32 && pci_entry_count_ < 96u; ++dev) {
            uint8_t headerType = static_cast<uint8_t>(PciCfgRead(bus, dev, 0, 0x0E));
            uint8_t functions = (headerType & 0x80u) ? 8u : 1u;
            for (uint8_t fn = 0; fn < functions && pci_entry_count_ < 96u; ++fn) {
                uint16_t vendor = static_cast<uint16_t>(PciCfgRead(bus, dev, fn, 0x00));
                if (vendor == 0xFFFFu) { if (fn == 0u) break; continue; }
                PciListEntry& e = pci_entries_[pci_entry_count_++];
                e.bus = bus; e.dev = dev; e.fn = fn;
                e.vendor = vendor;
                e.device = static_cast<uint16_t>(PciCfgRead(bus, dev, fn, 0x02));
                e.cls = static_cast<uint8_t>(PciCfgRead(bus, dev, fn, 0x0B));
                e.subclass = static_cast<uint8_t>(PciCfgRead(bus, dev, fn, 0x0A));
                e.progIf = static_cast<uint8_t>(PciCfgRead(bus, dev, fn, 0x09));
            }
        }
    }
}

void HardwareInfoComponent::CpuidRegs(uint32_t eaxIn, uint32_t ecxIn, uint32_t regs[4]) const {
    __asm__ __volatile__(
        "cpuid"
        : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3])
        : "a"(eaxIn), "c"(ecxIn));
}

const char* HardwareInfoComponent::CodecVendorName(uint16_t vendor) const {
    switch (vendor) {
        case 0x1AF4: return "QEMU";
        case 0x10EC: return "Realtek";
        case 0x8086: return "Intel";
        case 0x14F1: return "Conexant";
        case 0x111D: return "IDT";
        case 0x11D4: return "Analog Devices";
        case 0x1106: return "VIA";
        case 0x10DE: return "NVIDIA";
        case 0x1002: return "AMD";
        case 0x8384: return "SigmaTel";
        case 0x434D: return "C-Media";
        case 0x15AD: return "VMware";
        default:     return "Unknown";
    }
}

// One line for the Overview tab: who draws 3D
void HardwareInfoComponent::Format3dOverview(char* out, uint32_t outSize) {
    kos_gpu_info_t g = {};
    g.struct_size = sizeof g;
    (void)kos::drivers::gpu::virtio_gpu::VirtioGpuDriver::Query(&g);
    if (g.state == KOS_GPU_READY_3D) {
        kos::sys::snprintf(out, outSize, "%s%s", g.renderer[0] ? g.renderer : "VirGL ready",
                           g.host == KOS_GPU_HOST_SOFTWARE ? " | host CPU" : "");
    } else if (g.state != KOS_GPU_NONE) {
        kos::sys::snprintf(out, outSize, "VirtIO GPU | no 3D: %s", g.reason);
    } else {
        kos::sys::snprintf(out, outSize, "No 3D device");
    }
}

void HardwareInfoComponent::BuildGraphicsLines(char* buf, uint32_t bufSize) {
    AppendLine("Graphics Adapters");
    uint32_t shown = 0;
    for (uint32_t i = 0; i < pci_entry_count_ && shown < 4u; ++i) {
        const PciListEntry& e = pci_entries_[i];
        if (e.cls != 0x03u) continue;
        FormatPciSummary(buf, bufSize, PciVendorName(e.vendor, e.device), e.bus, e.dev, e.fn, e.vendor, e.device);
        AppendKV("Adapter", buf);
        ++shown;
    }
    if (!shown) AppendKV("Adapter", "No PCI display adapter");
    AppendKV("Desktop Drawn By", snapshot_.renderBackend);
    AppendKV("VMSVGA", snapshot_.vmsvgaReady ? "Ready" : "Disabled");
    kos_gpu_info_t g = {};
    g.struct_size = sizeof g;
    (void)kos::drivers::gpu::virtio_gpu::VirtioGpuDriver::Query(&g);
    if (g.state == KOS_GPU_NONE) { AppendKV("3D", "No 3D device"); return; }
    if (g.state != KOS_GPU_READY_3D) {
        kos::sys::snprintf(buf, bufSize, "%s: %s", g.state == KOS_GPU_NOT_STARTED ? "Not started" : "No", g.reason);
        AppendKV("3D", buf);
        return;
    }
    kos::sys::snprintf(buf, bufSize, "VirGL ready | GLSL %u | textures up to %u", g.glsl, g.max_texture);
    AppendKV("3D", buf);
    kos::sys::snprintf(buf, bufSize, "%s%s", g.renderer[0] ? g.renderer : "Not reported",
                       g.host == KOS_GPU_HOST_SOFTWARE ? " | host CPU" : "");
    AppendKV("3D Drawn By Host", buf);
    if (g.memory_total_kib == KOS_GPU_MEMORY_UNKNOWN) {
        AppendKV("3D Card Memory", "Not reported by the host");
    } else {
        const uint32_t total = g.memory_total_kib / 1024u;
        if (g.memory_free_kib == KOS_GPU_MEMORY_UNKNOWN) kos::sys::snprintf(buf, bufSize, "%u MiB", total);
        else kos::sys::snprintf(buf, bufSize, "%u MiB | %u MiB available to KOs", total, g.memory_free_kib / 1024u);
        AppendKV("3D Card Memory", buf);
    }
    kos::sys::snprintf(buf, bufSize, "%u contexts | %u resources, %u KiB | %u draws",
                       g.contexts, g.resources, g.resource_kib, g.draws);
    AppendKV("3D In Use", buf);
}

// One line for the Overview tab
void HardwareInfoComponent::FormatAudioOverview(char* out, uint32_t outSize) {
    using kos::drivers::audio::hda::HdaDriver;
    const auto& info = HdaDriver::Info();
    const auto* path = HdaDriver::Output();
    if (info.present) {
        kos::sys::snprintf(out, outSize, "%s | %s", PciVendorName(info.vendor_id, info.device_id),
                           path ? "analog output ready" : (info.ready ? "no output route" : "not ready"));
    } else if (snapshot_.audio.valid) {
        kos::sys::snprintf(out, outSize, "%s | no driver", PciVendorName(snapshot_.audio.vendor, snapshot_.audio.device));
    } else {
        kos::sys::snprintf(out, outSize, "No sound card");
    }
}

void HardwareInfoComponent::BuildAudioLines(char* buf, uint32_t bufSize) {
    using namespace kos::drivers::audio::hda;
    AppendLine("Audio Devices");
    const ControllerInfo& info = HdaDriver::Info();
    if (!info.present) {
        if (snapshot_.audio.valid) {
            // A multimedia device KOs has no driver for (AC'97, USB audio bridge...)
            FormatPciSummary(buf, bufSize, PciVendorName(snapshot_.audio.vendor, snapshot_.audio.device),
                             snapshot_.audio.bus, snapshot_.audio.dev, snapshot_.audio.fn,
                             snapshot_.audio.vendor, snapshot_.audio.device);
            AppendKV("PCI Device", buf);
            AppendKV("Driver", "None (only Intel HD Audio is supported)");
        } else {
            AppendKV("Controller", "No sound card");
        }
        AppendKV("Programs", "See 0 devices");
        return;
    }
    FormatPciSummary(buf, bufSize, PciVendorName(info.vendor_id, info.device_id),
                     (uint8_t)info.bus, (uint8_t)info.device, (uint8_t)info.function,
                     info.vendor_id, info.device_id);
    AppendKV("Controller", buf);
    kos::sys::snprintf(buf, bufSize, "%s | HDA %u.%u | %u out / %u in streams | IRQ %u",
                       info.ready ? "Ready" : "Reset failed",
                       info.caps.version_major, info.caps.version_minor,
                       info.caps.output_streams, info.caps.input_streams, info.irq_line);
    AppendKV("State", buf);
    const uint32_t codecs = HdaDriver::CodecCount();
    if (codecs == 0u) AppendKV("Codec", "None answered");
    for (uint32_t i = 0; i < codecs && i < 3u; ++i) {
        const Codec* c = HdaDriver::GetCodec(i);
        if (!c || !c->valid) continue;
        const uint16_t cv = (uint16_t)(c->vendor_id >> 16);
        char id[16];
        FormatPciId(id, sizeof(id), cv, (uint16_t)(c->vendor_id & 0xFFFFu));
        kos::sys::snprintf(buf, bufSize, "%s | %s | address %u | %u widgets",
                           CodecVendorName(cv), id, c->address, c->widget_count);
        AppendKV("Codec", buf);
    }
    const OutputPath* path = HdaDriver::Output();
    if (path) {
        kos::sys::snprintf(buf, bufSize, "Analog | pin %u -> DAC %u | %u Hz stereo 16-bit",
                           path->Pin(), path->Dac(), path->rate);
        AppendKV("Output", buf);
    } else {
        AppendKV("Output", "No usable analog output");
    }
    const kos::audio::Summary s = kos::audio::GetSummary();
    kos::sys::snprintf(buf, bufSize, "%s | %u stream(s) open",
                       s.running ? "audiod running" : "not running", s.streams);
    AppendKV("Service", buf);
    kos::sys::snprintf(buf, bufSize, "%u%%%s", (s.master_volume * 100u + KOS_AUDIO_VOLUME_UNITY / 2u) / KOS_AUDIO_VOLUME_UNITY,
                       s.master_muted ? " | muted" : "");
    AppendKV("Master Volume", buf);
}

const char* HardwareInfoComponent::InputSourceName(uint8_t src) const {
    if (src == 1u) return "IRQ";
    if (src == 2u) return "POLL";
    return "none";
}

void HardwareInfoComponent::RefreshSnapshot() {
    uint32_t regs[4] = {0, 0, 0, 0};
    for (int i = 0; i < 13; ++i) snapshot_.cpuVendor[i] = 0;
    for (int i = 0; i < 49; ++i) snapshot_.cpuBrand[i] = 0;

    CpuidRegs(0, 0, regs);
    uint32_t maxBasic = regs[0];
    reinterpret_cast<uint32_t*>(snapshot_.cpuVendor)[0] = regs[1];
    reinterpret_cast<uint32_t*>(snapshot_.cpuVendor)[1] = regs[3];
    reinterpret_cast<uint32_t*>(snapshot_.cpuVendor)[2] = regs[2];
    snapshot_.cpuVendor[12] = 0;

    CpuidRegs(0x80000000u, 0, regs);
    uint32_t maxExt = regs[0];
    if (maxExt >= 0x80000004u) {
        uint32_t* p = reinterpret_cast<uint32_t*>(snapshot_.cpuBrand);
        for (uint32_t leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf) {
            CpuidRegs(leaf, 0, regs);
            *p++ = regs[0]; *p++ = regs[1]; *p++ = regs[2]; *p++ = regs[3];
        }
    }

    snapshot_.cpuFamily = 0;
    snapshot_.cpuModel = 0;
    snapshot_.cpuStepping = 0;
    snapshot_.cpuLogical = 1;
    if (maxBasic >= 1u) {
        CpuidRegs(1, 0, regs);
        uint32_t eax = regs[0], ebx = regs[1];
        snapshot_.cpuStepping = eax & 0xFu;
        snapshot_.cpuModel = (eax >> 4) & 0xFu;
        snapshot_.cpuFamily = (eax >> 8) & 0xFu;
        uint32_t extModel = (eax >> 16) & 0xFu;
        uint32_t extFamily = (eax >> 20) & 0xFFu;
        if (snapshot_.cpuFamily == 0xFu) snapshot_.cpuFamily += extFamily;
        if (snapshot_.cpuFamily == 0x6u || snapshot_.cpuFamily == 0xFu) snapshot_.cpuModel += (extModel << 4);
        snapshot_.cpuLogical = (ebx >> 16) & 0xFFu;
        if (snapshot_.cpuLogical == 0u) snapshot_.cpuLogical = 1u;
    }

    snapshot_.totalFrames = 0;
    snapshot_.freeFrames = 0;
    snapshot_.heapSize = 0;
    snapshot_.heapUsed = 0;
    if (kos::sys::table()) {
        if (kos::sys::table()->get_total_frames) snapshot_.totalFrames = kos::sys::table()->get_total_frames();
        if (kos::sys::table()->get_free_frames) snapshot_.freeFrames = kos::sys::table()->get_free_frames();
        if (kos::sys::table()->get_heap_size) snapshot_.heapSize = kos::sys::table()->get_heap_size();
        if (kos::sys::table()->get_heap_used) snapshot_.heapUsed = kos::sys::table()->get_heap_used();
    }

    ScanPciClass(0x03u, snapshot_.display, snapshot_.displayCount);
    ScanPciClass(0x01u, snapshot_.storage, snapshot_.storageCount);
    ScanPciClass(0x02u, snapshot_.network, snapshot_.networkCount);
    ScanPciClass(0x04u, snapshot_.audio, snapshot_.audioCount);
    ScanPciAllDevices();

    snapshot_.vmsvgaReady = kos::drivers::gpu::vmsvga::IsReady();
    snapshot_.renderBackend = kos::gfx::Compositor::BackendName();
    snapshot_.keyboardDriverReady = (::kos::g_keyboard_driver_ptr != nullptr);
    snapshot_.mouseDriverReady = (::kos::g_mouse_driver_ptr != nullptr);
    snapshot_.keyboardInput = InputSourceName(::kos::g_kbd_input_source);
    snapshot_.mouseInput = InputSourceName(::kos::g_mouse_input_source);
    snapshot_.mousePackets = ::kos::drivers::mouse::g_mouse_packets;
    snapshot_.filesystemMounted = (::kos::fs::g_fs_ptr != nullptr);
}

void HardwareInfoComponent::BuildLinesForTab(HardwareTab tab) {
    line_count_ = 0;
    char buf[112];

    uint32_t usedFrames = (snapshot_.totalFrames >= snapshot_.freeFrames) ? (snapshot_.totalFrames - snapshot_.freeFrames) : 0u;
    uint32_t totalMiB = snapshot_.totalFrames / 256u;
    uint32_t freeMiB = snapshot_.freeFrames / 256u;
    uint32_t usedMiB = usedFrames / 256u;

    switch (tab) {
        case HardwareTab::Overview:
            AppendLine("System Hardware Dashboard");
            AppendKV("CPU", snapshot_.cpuBrand);
            kos::sys::snprintf(buf, sizeof(buf), "%s | %u CPUs online", snapshot_.cpuVendor,
                               kos::arch::x86::smp::OnlineCount());
            AppendKV("CPU Detail", buf);
            if (snapshot_.display.valid) {
                FormatPciSummary(buf, sizeof(buf), PciVendorName(snapshot_.display.vendor, snapshot_.display.device),
                                 snapshot_.display.bus, snapshot_.display.dev, snapshot_.display.fn,
                                 snapshot_.display.vendor, snapshot_.display.device);
                AppendKV("Graphics", buf);
            } else {
                AppendKV("Graphics", "No PCI display adapter");
            }
            Format3dOverview(buf, sizeof(buf));
            AppendKV("3D", buf);
            kos::sys::snprintf(buf, sizeof(buf), "%u/%u MiB used  (%u MiB free)", usedMiB, totalMiB, freeMiB);
            AppendKV("Memory", buf);
            FormatAudioOverview(buf, sizeof(buf));
            AppendKV("Audio", buf);
            break;
        case HardwareTab::Hardware:
            BuildHardware();
            break;
        case HardwareTab::CPU:
            AppendLine("CPU Information");
            AppendKV("Model", snapshot_.cpuBrand);
            AppendKV("Vendor", snapshot_.cpuVendor);
            kos::sys::snprintf(buf, sizeof(buf), "%u", snapshot_.cpuFamily); AppendKV("Family", buf);
            kos::sys::snprintf(buf, sizeof(buf), "%u", snapshot_.cpuModel); AppendKV("Model ID", buf);
            kos::sys::snprintf(buf, sizeof(buf), "%u", snapshot_.cpuStepping); AppendKV("Stepping", buf);
            break;
        case HardwareTab::Graphics:
            BuildGraphicsLines(buf, sizeof(buf));
            break;
        case HardwareTab::Memory:
            AppendLine("Memory State");
            kos::sys::snprintf(buf, sizeof(buf), "%u MiB", totalMiB); AppendKV("Physical Total", buf);
            kos::sys::snprintf(buf, sizeof(buf), "%u MiB", usedMiB); AppendKV("Physical Used", buf);
            kos::sys::snprintf(buf, sizeof(buf), "%u MiB", freeMiB); AppendKV("Physical Free", buf);
            break;
        case HardwareTab::Storage:
            AppendLine("Storage Controllers");
            if (snapshot_.storage.valid) AppendKV("Controller", PciVendorName(snapshot_.storage.vendor, snapshot_.storage.device));
            else AppendKV("Controller", "No PCI storage controller");
            break;
        case HardwareTab::Network:
            AppendLine("Network Adapters");
            if (snapshot_.network.valid) AppendKV("Primary Adapter", PciVendorName(snapshot_.network.vendor, snapshot_.network.device));
            else AppendKV("Primary Adapter", "No PCI network adapter");
            break;
        case HardwareTab::Audio:
            BuildAudioLines(buf, sizeof(buf));
            break;
        case HardwareTab::PCI: {
            AppendLine("PCI Device Inventory");
            uint32_t pageCount = (pci_entry_count_ + kPciPageSize - 1u) / kPciPageSize;
            if (pageCount == 0u) pageCount = 1u;
            if (pci_page_ >= pageCount) pci_page_ = pageCount - 1u;
            kos::sys::snprintf(buf, sizeof(buf), "%u device(s)  page %u/%u", pci_entry_count_, pci_page_ + 1u, pageCount);
            AppendKV("Summary", buf);
            AppendLine("BDF      VID:DID   CLS   IF   VENDOR");
            AppendLine("--------------------------------------------");
            uint32_t start = pci_page_ * kPciPageSize;
            uint32_t end = start + kPciPageSize;
            if (end > pci_entry_count_) end = pci_entry_count_;
            for (uint32_t i = start; i < end; ++i) {
                FormatPciTableRow(buf, sizeof(buf), pci_entries_[i]);
                AppendLine(buf);
            }
            break;
        }
        case HardwareTab::Controllers:
            AppendLine("Controllers and Runtime Drivers");
            AppendKV("Keyboard Driver", snapshot_.keyboardDriverReady ? "Loaded" : "Not loaded");
            AppendKV("Mouse Driver", snapshot_.mouseDriverReady ? "Loaded" : "Not loaded");
            AppendKV("Keyboard Input", snapshot_.keyboardInput);
            AppendKV("Mouse Input", snapshot_.mouseInput);
            break;
        default:
            break;
    }
}

bool HardwareInfoComponent::GetTabLayout(const kos::gfx::WindowDesc& d,
                                         uint32_t& cx, uint32_t& cy, uint32_t& cw, uint32_t& ch,
                                         uint32_t& tabX, uint32_t& tabY, uint32_t& tabW) const {
    const uint32_t flags = kos::ui::GetWindowFlags(GetWindowId());
    const bool frameless = (flags & kos::ui::WF_Frameless) != 0u;
    cx = d.x + 1u;
    cy = d.y + (frameless ? 1u : (kos::ui::TitleBarHeight() + 1u));
    cw = (d.w > 2u) ? d.w - 2u : d.w;
    if (frameless) ch = (d.h > 2u) ? d.h - 2u : d.h;
    else {
        const uint32_t chrome = kos::ui::TitleBarHeight() + 2u;
        ch = (d.h > chrome) ? (d.h - chrome) : 0u;
    }
    if (cw < 120u || ch < 80u) return false;
    tabX = cx + 6u;
    tabY = cy + 4u;
    uint32_t availW = (cw > 12u) ? (cw - 12u) : 0u;
    if (availW < (kHwTabs * 40u)) return false;
    tabW = availW / kHwTabs;
    if (tabW < 44u) tabW = 44u;
    return true;
}

bool HardwareInfoComponent::HandleTabClick(int mx, int my) {
    uint32_t hitWin = 0;
    kos::ui::HitRegion hitRegion = kos::ui::HitRegion::None;
    if (!kos::ui::HitTestDetailed(mx, my, hitWin, hitRegion) || hitWin != GetWindowId()) return false;
    kos::gfx::WindowDesc d;
    if (!kos::ui::GetWindowDesc(GetWindowId(), d)) return false;
    uint32_t cx, cy, cw, ch, tabX, tabY, tabW;
    if (!GetTabLayout(d, cx, cy, cw, ch, tabX, tabY, tabW)) return false;
    uint32_t ux = static_cast<uint32_t>(mx), uy = static_cast<uint32_t>(my);
    if (ux < tabX || ux >= tabX + tabW * kHwTabs || uy < tabY || uy >= tabY + kHwTabStripH) return false;
    uint32_t idx = (ux - tabX) / tabW;
    if (idx >= kHwTabs) return false;
    if (static_cast<HardwareTab>(idx) != active_tab_) { pci_page_ = 0; HideIdentifiers(); }
    active_tab_ = static_cast<HardwareTab>(idx);
    BuildLinesForTab(active_tab_);
    return true;
}

bool HardwareInfoComponent::HandlePciPagerClick(int mx, int my) {
    if (active_tab_ != HardwareTab::PCI || !pci_btns_visible_) return false;
    uint32_t hitWin = 0;
    kos::ui::HitRegion hitRegion = kos::ui::HitRegion::None;
    if (!kos::ui::HitTestDetailed(mx, my, hitWin, hitRegion) || hitWin != GetWindowId()) return false;
    auto inRect = [&](const kos::gfx::Rect& r) -> bool {
        uint32_t ux = static_cast<uint32_t>(mx), uy = static_cast<uint32_t>(my);
        return (ux >= r.x && ux < r.x + r.w && uy >= r.y && uy < r.y + r.h);
    };
    uint32_t pageCount = (pci_entry_count_ + kPciPageSize - 1u) / kPciPageSize;
    if (pageCount == 0u) pageCount = 1u;
    if (inRect(pci_prev_btn_) && pci_page_ > 0u) { --pci_page_; BuildLinesForTab(HardwareTab::PCI); return true; }
    if (inRect(pci_next_btn_) && (pci_page_ + 1u) < pageCount) { ++pci_page_; BuildLinesForTab(HardwareTab::PCI); return true; }
    return false;
}

void HardwareInfoComponent::Render() {
    const uint32_t wid = GetWindowId();
    if (!wid) return;
    kos::gfx::WindowDesc d;
    if (!kos::ui::GetWindowDesc(wid, d)) return;

    // Time based (not frame based): the window manager only renders when
    // something changes, so frame counts no longer measure time.
    {
        const uint32_t nowMs = kos::services::ServiceManager::UptimeMs();
        if (hw_reveal_ && nowMs - hw_reveal_at_ >= kRevealMs) {
            HideIdentifiers();
            kos::sys::snprintf(hw_status_, sizeof hw_status_, "Identifiers hidden again after 60 s");
            refresh_ticks_ = 0;
        }
        if (refresh_ticks_ == 0u || nowMs == 0u || (nowMs - refresh_ticks_) >= 1500u) {
            RefreshSnapshot();
            BuildLinesForTab(active_tab_);
            refresh_ticks_ = nowMs ? nowMs : 1u;
        }
    }

    constexpr uint32_t kBgA = theme::kSurface;
    constexpr uint32_t kPanel = 0xFF1A2130u;
    constexpr uint32_t kBorderHi = theme::kBorderStrong;
    constexpr uint32_t kBorderLo = theme::kBorder;
    constexpr uint32_t kFg = theme::kTextPrimary;
    constexpr uint32_t kLabel = theme::kTextSecondary;
    constexpr uint32_t kShadow = 0xFF0A0E15u;
    constexpr uint32_t kBtn = theme::kSurfaceRaised;

    uint32_t cx, cy, cw, ch, tabX, tabY, tabW;
    if (!GetTabLayout(d, cx, cy, cw, ch, tabX, tabY, tabW)) return;

    kos::gfx::Compositor::FillRect(cx, cy, cw, ch, kBgA);
    DrawFrameRect(cx, cy, cw, ch, kBorderHi, kBorderLo);

    for (uint32_t ti = 0; ti < kHwTabs; ++ti) {
        uint32_t tx = tabX + ti * tabW;
        bool active = (ti == static_cast<uint32_t>(active_tab_));
        uint32_t tabBg = active ? theme::kTaskBtnFocused : theme::kSurfaceRaised;
        kos::gfx::Compositor::FillRect(tx, tabY, tabW - 1u, kHwTabStripH, tabBg);
        kos::gfx::Compositor::FillRect(tx, tabY + kHwTabStripH - (active ? 2u : 1u), tabW - 1u,
                                       active ? 2u : 1u, active ? theme::kAccent : kBorderLo);
        const char* name = kTabTitles[ti];
        uint32_t len = 0; while (name[len]) ++len;
        uint32_t nameX = tx + ((tabW > len * 8u) ? ((tabW - len * 8u) / 2u) : 2u);
        DrawText8x8Shadowed(nameX, tabY + 5u, name,
                            active ? 0xFFFFFFFFu : theme::kTextSecondary, kShadow);
    }

    uint32_t panelX = cx + 6u;
    uint32_t panelY = tabY + kHwTabStripH + 6u;
    uint32_t panelW = (cw > 12u) ? (cw - 12u) : 0u;
    uint32_t panelH = (cy + ch > panelY + 6u) ? ((cy + ch) - panelY - 6u) : 0u;
    if (panelW < 10u || panelH < 10u) return;
    kos::gfx::Compositor::FillRect(panelX, panelY, panelW, panelH, kPanel);
    DrawFrameRect(panelX, panelY, panelW, panelH, kBorderHi, kBorderLo);

    pci_btns_visible_ = false;
    pci_prev_btn_ = {0, 0, 0, 0};
    pci_next_btn_ = {0, 0, 0, 0};
    if (active_tab_ == HardwareTab::Hardware) {
        RenderHardware(panelX, panelY, panelW, panelH);
        return;
    }
    if (active_tab_ == HardwareTab::PCI) {
        uint32_t btnW = 54u, btnH = 12u;
        uint32_t by = (panelY + panelH > btnH + 3u) ? (panelY + panelH - btnH - 3u) : panelY;
        uint32_t nextX = (panelX + panelW > btnW + 6u) ? (panelX + panelW - btnW - 6u) : panelX;
        uint32_t prevX = (nextX > btnW + 6u) ? (nextX - btnW - 6u) : panelX;
        pci_prev_btn_ = {prevX, by, btnW, btnH};
        pci_next_btn_ = {nextX, by, btnW, btnH};
        pci_btns_visible_ = true;
        kos::gfx::Compositor::FillRect(prevX, by, btnW, btnH, kBtn);
        kos::gfx::Compositor::FillRect(nextX, by, btnW, btnH, kBtn);
    }

    uint32_t textX = panelX + 6u;
    uint32_t textY = panelY + 6u;
    uint32_t valueX = panelX + (panelW > 280u ? panelW / 3u : 98u);
    uint32_t rowH = 10u;
    uint32_t footerReserve = (active_tab_ == HardwareTab::PCI) ? 16u : 0u;
    uint32_t maxRows = (panelH > (12u + footerReserve)) ? ((panelH - 12u - footerReserve) / rowH) : 0u;
    uint32_t maxLabelChars = (valueX > textX + 8u) ? ((valueX - textX - 8u) / 8u) : 0u;
    uint32_t maxValueChars = (panelX + panelW > valueX + 8u) ? ((panelX + panelW - valueX - 8u) / 8u) : 0u;

    for (uint32_t row = 0; row < line_count_ && row < maxRows; ++row) {
        const char* text = lines_[row];
        const char* split = nullptr;
        for (const char* p = text; *p; ++p) { if (*p == '\t') { split = p; break; } }
        uint32_t y = textY + row * rowH;
        if (!split) {
            uint32_t rowColor = (active_tab_ == HardwareTab::PCI && row >= 4u)
                ? PciClassRowColor(pci_entries_[pci_page_ * kPciPageSize + (row - 4u)].cls)
                : 0xFFFFFFFFu;
            DrawText8x8ShadowedN(textX, y, text, maxValueChars, rowColor, kShadow);
            continue;
        }
        uint32_t labelLen = static_cast<uint32_t>(split - text);
        uint32_t valueLen = 0; while (split[1 + valueLen]) ++valueLen;
        if (labelLen > maxLabelChars) labelLen = maxLabelChars;
        if (valueLen > maxValueChars) valueLen = maxValueChars;
        DrawText8x8ShadowedN(textX, y, text, labelLen, kLabel, kShadow);
        DrawText8x8ShadowedN(valueX, y, split + 1, valueLen, kFg, kShadow);
    }
}

bool HardwareInfoComponent::OnInputEvent(const input::InputEvent& event) {
    if (event.type == input::EventType::MousePress && event.mouse_data.changed_button == 1u) {
        bool handled = HandleTabClick(event.mouse_data.x, event.mouse_data.y);
        handled = HandlePciPagerClick(event.mouse_data.x, event.mouse_data.y) || handled;
        if (!handled && active_tab_ == HardwareTab::Hardware)
            handled = HandleHardwareClick(event.mouse_data.x, event.mouse_data.y);
        if (handled) InvalidateContent();
        return handled;
    }
    return false;
}

void HardwareInfoComponent::OnWindowResized(uint32_t width, uint32_t height) {
    (void)width;
    (void)height;
    refresh_ticks_ = 0;
    InvalidateContent();
}

// ---- Hardware tab (#334) ----------------------------------------------------

namespace {
namespace hwtab = kos::hwinfo::tab;

bool SessionIsAdministrator() {
    const auto* users = kos::services::GetUserService();
    return users && users->CurrentUser() && users->IsSuperuser();
}

// The same records and the same rule as KOS_SC_HW_INVENTORY: identifiers only
// for the administrator, and only when the record asks for them.
int32_t SessionQuery(kos_hw_record_t& record, void*) {
    return kos::hwinfo::QueryInventory(record, SessionIsAdministrator());
}

// Text for the clipboard; wiped after each copy (it may hold identifiers).
char s_hw_copy[kos::ui::clipboard::kCapacity];

void WipeCopy() {
    volatile char* p = s_hw_copy;
    for (uint32_t i = 0; i < sizeof s_hw_copy; ++i) p[i] = 0;
}
}  // namespace

void HardwareInfoComponent::HideIdentifiers() {
    hw_reveal_ = false;
    hw_reveal_at_ = 0;
}

void HardwareInfoComponent::BuildHardware() {
    hwtab::Build(SessionQuery, nullptr, hw_view_, hw_reveal_, hw_lines_);
    // Leave no identifier behind once they are hidden again.
    if (!hw_reveal_)
        for (uint32_t i = hw_lines_.count; i < hwtab::kLines; ++i) hw_lines_.text[i][0] = 0;
}

void HardwareInfoComponent::HardwareAction(uint32_t action) {
    const uint32_t pages = hw_rows_ ? (hw_lines_.count + hw_rows_ - 1u) / hw_rows_ : 1u;
    switch (action) {
    case 0: {   // Copy summary: never asks for identifiers
        const uint32_t n = hwtab::Summary(SessionQuery, nullptr, s_hw_copy, sizeof s_hw_copy);
        const bool ok = kos::ui::clipboard::Copy(s_hw_copy, n, false);
        WipeCopy();
        kos::sys::snprintf(hw_status_, sizeof hw_status_, ok
            ? (n + 1u >= sizeof s_hw_copy ? "Summary copied (cut at 4 KiB); Ctrl+V pastes it in a terminal"
                                         : "Summary copied, without identifiers; Ctrl+V pastes it in a terminal")
            : "Nothing copied: no user is logged in");
        break;
    }
    case 1:     // Reveal / Hide
        if (hw_reveal_) {
            HideIdentifiers();
            kos::sys::snprintf(hw_status_, sizeof hw_status_, "Identifiers hidden");
        } else if (!SessionIsAdministrator()) {
            kos::sys::snprintf(hw_status_, sizeof hw_status_, "Only an administrator can reveal identifiers");
        } else {
            hw_reveal_ = true;
            hw_reveal_at_ = kos::services::ServiceManager::UptimeMs();
            kos::sys::snprintf(hw_status_, sizeof hw_status_, "Identifiers shown for 60 s");
        }
        BuildHardware();
        break;
    case 2: {   // Copy IDs: only while revealed, and the kernel decides again
        if (!hw_reveal_) {
            kos::sys::snprintf(hw_status_, sizeof hw_status_, "Reveal the identifiers first");
            break;
        }
        const uint32_t n = hwtab::Identifiers(SessionQuery, nullptr, s_hw_copy, sizeof s_hw_copy);
        const bool ok = n && kos::ui::clipboard::Copy(s_hw_copy, n, true);
        WipeCopy();
        kos::sys::snprintf(hw_status_, sizeof hw_status_, ok
            ? "Identifiers copied; the clipboard forgets them after 60 s"
            : (SessionIsAdministrator() ? "No identifier reported to copy"
                                        : "Only an administrator can copy identifiers"));
        break;
    }
    case 3: if (hw_page_) --hw_page_; break;
    case 4: if (hw_page_ + 1u < pages) ++hw_page_; break;
    }
}

bool HardwareInfoComponent::HandleHardwareClick(int mx, int my) {
    uint32_t hitWin = 0;
    kos::ui::HitRegion hitRegion = kos::ui::HitRegion::None;
    if (!kos::ui::HitTestDetailed(mx, my, hitWin, hitRegion) || hitWin != GetWindowId()) return false;
    const uint32_t ux = static_cast<uint32_t>(mx), uy = static_cast<uint32_t>(my);
    auto in = [&](const kos::gfx::Rect& r) { return r.w && ux >= r.x && ux < r.x + r.w && uy >= r.y && uy < r.y + r.h; };
    for (uint32_t v = 0; v < hwtab::kViews; ++v) {
        if (!in(hw_view_btn_[v])) continue;
        if (hwtab::View(v) != hw_view_) {
            hw_view_ = hwtab::View(v);
            hw_page_ = 0;
            HideIdentifiers();
            hw_status_[0] = 0;
            BuildHardware();
        }
        return true;
    }
    for (uint32_t a = 0; a < kHwActions; ++a)
        if (in(hw_action_btn_[a])) { HardwareAction(a); return true; }
    return false;
}

void HardwareInfoComponent::RenderHardware(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    constexpr uint32_t kShadow = 0xFF0A0E15u;
    constexpr uint32_t kBtnH = 12u, kRowH = 10u;
    for (auto& r : hw_view_btn_) r = {0, 0, 0, 0};
    for (auto& r : hw_action_btn_) r = {0, 0, 0, 0};
    if (w < 120u || h < 3u * kBtnH + 24u) return;

    auto button = [&](kos::gfx::Rect& r, uint32_t bx, uint32_t by, uint32_t bw, const char* label, bool active, bool enabled) {
        r = {bx, by, bw, kBtnH};
        kos::gfx::Compositor::FillRect(bx, by, bw, kBtnH, active ? theme::kTaskBtnFocused : theme::kSurfaceRaised);
        uint32_t len = 0; while (label[len]) ++len;
        const uint32_t cols = bw > 4u ? (bw - 4u) / 8u : 0u;
        const uint32_t shown = len < cols ? len : cols;
        DrawText8x8ShadowedN(bx + (bw > shown * 8u ? (bw - shown * 8u) / 2u : 2u), by + 2u, label, shown,
                             enabled ? (active ? 0xFFFFFFFFu : theme::kTextPrimary) : theme::kTextSecondary, kShadow);
    };

    // Views
    const uint32_t inner = w - 12u;
    const uint32_t vw = inner / hwtab::kViews;
    for (uint32_t v = 0; v < hwtab::kViews; ++v)
        button(hw_view_btn_[v], x + 6u + v * vw, y + 4u, vw > 2u ? vw - 2u : vw,
               hwtab::ViewName(hwtab::View(v)), hwtab::View(v) == hw_view_, true);

    // Footer: actions and the status line
    const uint32_t footY = y + h - kBtnH - 4u;
    const uint32_t statusY = footY - 11u;
    const bool admin = SessionIsAdministrator();
    const char* labels[kHwActions] = {"Copy summary", hw_reveal_ ? "Hide IDs" : "Reveal IDs", "Copy IDs", "<", ">"};
    const uint32_t widths[kHwActions] = {108u, 84u, 76u, 20u, 20u};
    uint32_t bx = x + 6u;
    for (uint32_t a = 0; a < kHwActions; ++a) {
        if (bx + widths[a] > x + w - 6u) break;
        const bool enabled = a == 1 ? (admin || hw_reveal_) : a == 2 ? (admin && hw_reveal_) : true;
        button(hw_action_btn_[a], bx, footY, widths[a], labels[a], a == 1 && hw_reveal_, enabled);
        bx += widths[a] + 4u;
    }

    // Lines, a page at a time
    const uint32_t top = y + 4u + kBtnH + 6u;
    const uint32_t rows = statusY > top + kRowH ? (statusY - top) / kRowH : 1u;
    hw_rows_ = rows ? rows : 1u;
    const uint32_t pages = (hw_lines_.count + hw_rows_ - 1u) / hw_rows_;
    if (hw_page_ && hw_page_ >= pages) hw_page_ = pages ? pages - 1u : 0u;
    const uint32_t textX = x + 6u;
    const uint32_t valueX = x + (w > 300u ? w / 4u + 20u : 110u);
    const uint32_t maxLabel = valueX > textX + 8u ? (valueX - textX - 8u) / 8u : 0u;
    const uint32_t maxValue = x + w > valueX + 8u ? (x + w - valueX - 8u) / 8u : 0u;
    const uint32_t maxLine = w > 12u ? (w - 12u) / 8u : 0u;
    for (uint32_t row = 0; row < hw_rows_; ++row) {
        const uint32_t i = hw_page_ * hw_rows_ + row;
        if (i >= hw_lines_.count) break;
        const char* text = hw_lines_.text[i];
        const char* split = nullptr;
        for (const char* p = text; *p; ++p) if (*p == '\t') { split = p; break; }
        const uint32_t ry = top + row * kRowH;
        if (!split) {   // a heading
            DrawText8x8ShadowedN(textX, ry, text, maxLine, theme::kAccent, kShadow);
            continue;
        }
        uint32_t labelLen = static_cast<uint32_t>(split - text);
        uint32_t valueLen = 0; while (split[1 + valueLen]) ++valueLen;
        auto starts = [&](const char* k) { uint32_t j = 0; while (k[j] && text[j] == k[j]) ++j; return !k[j]; };
        const bool status = starts("Status\t") || starts("Source\t") || starts("Identifiers\t");
        DrawText8x8ShadowedN(textX, ry, text, labelLen < maxLabel ? labelLen : maxLabel, theme::kTextSecondary, kShadow);
        DrawText8x8ShadowedN(valueX, ry, split + 1, valueLen < maxValue ? valueLen : maxValue,
                             status ? theme::kTextSecondary : theme::kTextPrimary, kShadow);
    }

    char status[128];
    if (hw_status_[0]) kos::sys::snprintf(status, sizeof status, "%s", hw_status_);
    else status[0] = 0;
    char page[24];
    kos::sys::snprintf(page, sizeof page, "page %u/%u", hw_page_ + 1u, pages ? pages : 1u);
    uint32_t pageCols = 0; while (page[pageCols]) ++pageCols;
    const uint32_t statusCols = maxLine > pageCols + 2u ? maxLine - pageCols - 2u : 0u;
    DrawText8x8ShadowedN(textX, statusY, status, statusCols, theme::kTextSecondary, kShadow);
    if (maxLine > pageCols) DrawText8x8ShadowedN(x + w - 6u - pageCols * 8u, statusY, page, pageCols, theme::kTextSecondary, kShadow);
}

// ============================================================================
// FileBrowser Component
// ============================================================================

const FileBrowserComponent::Bookmark FileBrowserComponent::kBookmarks[kBookmarkCount] = {
    { "Root /", "/" },
    { "Home", "/home" },
    { "/bin", "/bin" },
    { "/etc", "/etc" },
    { "/var", "/var" },
    { "/var/log", "/var/log" },
};

namespace fbname = file_browser_names;
namespace vfat = kos::fs::vfat;
namespace homes = kos::services::user_home;

static const char* FileBrowserHomeOwner(uint32_t uid) {
    const auto* users = kos::services::GetUserService();
    for (int32_t i = 0; users && i < users->UserCount(); ++i) {
        const auto* user = users->UserAt(i);
        if (user && user->uid == uid && user->name[0]) return user->name;
    }
    return nullptr;
}

const char* FileBrowserComponent::EntryLabel(const kos::fs::DirEntryV2& entry) const {
    uint32_t uid = 0;
    if (entry.isDir && homes::IsDirectory(current_path_)) {
        const char* tail = homes::UidTail(entry.name, uid);
        if (tail && !*tail)
            if (const char* name = FileBrowserHomeOwner(uid)) return name;
    }
    return entry.name;
}


static void DrawFileLabel(uint32_t x, uint32_t y, const char* text, uint32_t cols,
                          uint32_t fg, uint32_t shadow = 0) {
    fbname::DrawLabel(text, cols, [=](unsigned col, uint32_t cp) {
        const auto accent = fbname::LatinAccent(cp);
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[(accent.base ? accent.base : cp) - 32u];
        uint8_t accented[8] = {};
        if (accent.mark) {
            const bool upper = accent.base >= 'A' && accent.base <= 'Z';
            for (unsigned i = 2; i < 8; ++i) accented[i] = glyph[upper ? i - 1 : i];
            if (accent.base == 'i') accented[2] = 0;
            accented[0] = accent.mark == 1 ? 0x10 : accent.mark == 2 ? 0x2c : 0x24;
            accented[1] = accent.mark == 1 ? 0x08 : accent.mark == 2 ? 0x1a : 0;
            glyph = accented;
        }
        DrawGlyph8x8Shadowed(x + col * 8u, y, glyph, fg, shadow);
    });
}

static bool BrowserContains(const kos::gfx::Rect& r, int x, int y) {
    return x >= static_cast<int>(r.x) && x < static_cast<int>(r.x + r.w) &&
           y >= static_cast<int>(r.y) && y < static_cast<int>(r.y + r.h);
}

// Always compare the unabridged directory record, not the label drawn on screen.
static bool BrowserEntryPresent(kos::fs::Filesystem& disk, const char* dir,
                                const kos::fs::DirEntryV2& expected) {
    struct Match { const kos::fs::DirEntryV2& entry; bool found; } ctx{expected, false};
    const int32_t n = disk.EnumDirV2(dir, [](const kos::fs::DirEntryV2* e, void* raw) {
        auto& m = *static_cast<Match*>(raw);
        m.found = fbname::Equal(e->name, m.entry.name) &&
                  fbname::Equal(e->shortName, m.entry.shortName) &&
                  e->attr == m.entry.attr && e->isDir == m.entry.isDir && e->size == m.entry.size;
        return !m.found;
    }, &ctx);
    return n >= 0 && ctx.found;
}

bool FileBrowserComponent::EnumDirCallback(const kos::fs::DirEntryV2* entry, void* userdata) {
    auto& self = *static_cast<FileBrowserComponent*>(userdata);
    if (!entry || (entry->attr & 8u) || fbname::Equal(entry->name, ".") ||
        fbname::Equal(entry->name, "..")) return true;
    // The certificate store (#620) is not shown, so nothing here reaches it
    char path[sizeof(self.current_path_)];
    if (!fbname::Join(self.current_path_, reinterpret_cast<const char*>(entry->name), path, sizeof(path)) ||
        kos::lib::IsCertStorePath(path)) return true;
    if (self.entry_count_ == kMaxEntries) { self.has_more_ = true; return false; }
    self.entries_[self.entry_count_++] = *entry;
    return true;
}

static void BrowserCopyPath(char* out, const char* in, unsigned cap) {
    unsigned i = 0;
    for (; in[i] && i + 1 < cap; ++i) out[i] = in[i];
    out[i] = 0;
}

void FileBrowserComponent::GoUp() {
    unsigned len = fbname::Length(current_path_);
    if (len <= 1u) return;
    char parent[sizeof(current_path_)];
    BrowserCopyPath(parent, current_path_, sizeof(parent));
    while (len > 1u && parent[len - 1] != '/') --len;
    // The folder we leave is selected in its parent
    BrowserCopyPath(reveal_, parent + len, sizeof(reveal_));
    parent[len > 1u ? len - 1u : 1u] = 0;
    NavigateTo(parent);
    RefreshEntries();
}

void FileBrowserComponent::GoBack(bool forward) {
    auto& from = forward ? forward_ : back_;
    auto& from_count = forward ? forward_count_ : back_count_;
    auto& to = forward ? back_ : forward_;
    auto& to_count = forward ? back_count_ : forward_count_;
    if (!from_count) return;
    char path[sizeof(current_path_)];
    BrowserCopyPath(path, from[--from_count], sizeof(path));
    if (to_count == kHistory) {                    // forget the oldest
        for (uint32_t i = 1; i < kHistory; ++i) BrowserCopyPath(to[i - 1], to[i], sizeof(to[i]));
        --to_count;
    }
    BrowserCopyPath(to[to_count++], current_path_, sizeof(to[0]));
    NavigateTo(path, false);
    RefreshEntries();
    if (list_error_) status_ = "Folder no longer available";
}

void FileBrowserComponent::GoHome() {
    char home[homes::PathCapacity];
    const auto* users = kos::services::GetUserService();
    const auto* user = users ? users->CurrentUser() : nullptr;
    auto* fs = kos::fs::g_fs_ptr;
    if (!user || !homes::ExpandShortcut("~", user->uid, home, sizeof(home)) || !fs || !fs->DirExists(home))
        BrowserCopyPath(home, "/home", sizeof(home));
    NavigateTo(home);
    RefreshEntries();
}

bool FileBrowserComponent::NavEnabled(Nav nav) const {
    switch (nav) {
        case NavBack: return back_count_ != 0;
        case NavForward: return forward_count_ != 0;
        case NavUp: return HasParent();
        default: return true;
    }
}

void FileBrowserComponent::NavigateTo(const char* path, bool remember) {
    const auto len = fbname::Length(path);
    if (len >= sizeof(current_path_)) { status_ = "Path too long"; return; }
    if (remember && !fbname::Equal(path, current_path_)) {
        if (back_count_ == kHistory) {
            for (uint32_t i = 1; i < kHistory; ++i) BrowserCopyPath(back_[i - 1], back_[i], sizeof(back_[i]));
            --back_count_;
        }
        BrowserCopyPath(back_[back_count_++], current_path_, sizeof(back_[0]));
        forward_count_ = 0;
    }
    for (unsigned i = 0; i <= len; ++i) current_path_[i] = path[i];
    needs_refresh_ = true;
    top_ = 0;
    selected_ = -1;
    status_ = nullptr;
    action_ = Action::None;
    kos_menu_close(&menu_);
}

int32_t FileBrowserComponent::RowEntry(uint32_t row) const {
    if (HasParent()) {
        if (row == 0u) return kParentRow;
        --row;
    }
    return row < entry_count_ ? static_cast<int32_t>(row) : -1;
}

uint32_t FileBrowserComponent::EntryRow(int32_t entry) const {
    if (entry == kParentRow) return 0u;
    return static_cast<uint32_t>(entry) + (HasParent() ? 1u : 0u);
}

void FileBrowserComponent::ScrollBy(int32_t rows) {
    const uint32_t count = RowCount();
    const uint32_t max = count > rows_shown_ ? count - rows_shown_ : 0u;
    int32_t top = static_cast<int32_t>(top_) + rows;
    if (top < 0) top = 0;
    top_ = static_cast<uint32_t>(top) > max ? max : static_cast<uint32_t>(top);
}

void FileBrowserComponent::KeepVisible(int32_t entry) {
    if (entry == -1) return;
    const uint32_t row = EntryRow(entry);
    if (row < top_) top_ = row;
    else if (row >= top_ + rows_shown_) top_ = row - rows_shown_ + 1u;
}

void FileBrowserComponent::Select(int32_t entry) {
    selected_ = entry;
    last_clicked_ = -1;
    KeepVisible(entry);
}

void FileBrowserComponent::OpenEntry(uint32_t index) {
    if (index >= entry_count_) return;
    const auto& entry = entries_[index];
    char path[sizeof(current_path_)];
    if (!fbname::Join(current_path_, entry.name, path, sizeof(path))) {
        status_ = "Path too long"; return;
    }
    auto* fs = kos::fs::g_fs_ptr;
    if (entry.isDir) {
        if (fs && fs->DirExists(path)) { NavigateTo(path); RefreshEntries(); }
        else { RefreshEntries(); status_ = "Folder no longer available"; }
    } else if (kos::sys::IsIsolatedProgramName(entry.name)) {
        char launch[255] = {};
        if (!kos::ui::kcc_project::AppendCommandArg(launch, sizeof(launch), path)) {
            status_ = "Program path too long"; return;
        }
        const auto win = kos::services::WindowManager::SpawnTerminal(false);
        auto* shell = win ? kos::console::ThreadedShellAPI::ShellForWindow(win) : nullptr;
        status_ = shell && shell->QueueProgram(launch, current_path_)
            ? "Opening isolated program" : "Could not open the terminal";
    } else if (char command[32]; fbname::BinCommand(current_path_, entry.name, command, sizeof(command))) {
        // A program of /bin runs as if its name were typed in a terminal:
        // the bundled Ring 3 program, never the ELF file itself
        if (fbname::Equal(command, "ide")) { kos::ui::ide::Open(); return; }
        const char* bundled = kos::sys::BundledCommand(command);
        if (!bundled) { status_ = "Not a program KOs can run"; return; }
        const auto win = kos::services::WindowManager::SpawnTerminal(false);
        auto* shell = win ? kos::console::ThreadedShellAPI::ShellForWindow(win) : nullptr;
        status_ = shell && shell->QueueCommand(bundled) ? "Opening program" : "Could not open the terminal";
    } else if (kos::ui::ide::IsEditableFile(entry.name)) {
        if (!kos::ui::ide::CanOpenPath(path)) { status_ = "Path too long for IDE"; return; }
        if (kos::lib::IsCertStorePath(path)) { status_ = "Protected file"; return; }
        uint8_t byte = 0;
        if (!fs || fs->ReadFile(path, &byte, 1) < 0) { status_ = "File no longer available"; return; }
        kos::ui::ide::Open(path);
    } else status_ = "No viewer for this file";
}

void FileBrowserComponent::RefreshEntries() {
    last_clicked_ = -1;
    kos_menu_close(&menu_);
    entry_count_ = 0;
    selected_ = -1;
    visible_count_ = 0;
    top_ = 0;
    has_more_ = false;
    auto* fs = kos::fs::g_fs_ptr;
    // Allocate the directory cache only when the Explorer is opened.
    if (fs && !entries_)
        entries_ = static_cast<kos::fs::DirEntryV2*>(
            kos::memory::Heap::Alloc(sizeof(kos::fs::DirEntryV2) * kMaxEntries));
    list_error_ = fs && (!entries_ || kos::lib::IsCertStorePath(current_path_) ||
                         fs->EnumDirV2(current_path_, EnumDirCallback, this) < 0);
    if (list_error_) entry_count_ = 0;
    needs_refresh_ = false;
    if (reveal_[0]) {
        for (uint32_t i = 0; i < entry_count_; ++i)
            if (fbname::Equal(entries_[i].name, reveal_)) { selected_ = static_cast<int32_t>(i); break; }
        reveal_[0] = 0;
    }
}

void FileBrowserComponent::StartAction(Action action) {
    if (!kos::fs::g_fs_ptr || list_error_) return;
    if (kos::sys::IsProtectedPath(current_path_)) {
        status_ = "System folder is protected"; return;
    }
    if (action != Action::NewFolder && (selected_ < 0 || static_cast<unsigned>(selected_) >= entry_count_)) {
        status_ = "Select a file or folder first"; return;
    }
    if (action != Action::NewFolder) {
        char path[sizeof(current_path_)];
        if (!fbname::Join(current_path_, entries_[selected_].name, path, sizeof(path))) {
            status_ = "Path too long"; return;
        }
        if (kos::sys::IsProtectedPath(path) || (entries_[selected_].attr & 1u)) {
            status_ = "This item is protected"; return;
        }
    }
    last_clicked_ = -1;
    confirm_left_ = false;
    action_ = action;
    status_ = nullptr;
    input_[0] = 0;
    input_size_ = 0;
    if (action == Action::Rename)
        input_size_ = fbname::EscapeName(entries_[selected_].name, input_, sizeof(input_));
}

void FileBrowserComponent::ApplyAction() {
    const auto action = action_;
    char target[sizeof(current_path_)], source[sizeof(current_path_)], name[vfat::MaxNameBytes + 1];
    if (action != Action::Delete) {
        if (!fbname::DecodeName(input_, name)) { status_ = "Invalid name; accents: \\u{HEX}"; return; }
        if (!fbname::Join(current_path_, name, target, sizeof(target))) { status_ = "Path too long"; return; }
        if (kos::sys::IsProtectedPath(target)) { status_ = "System folder is protected"; return; }
    }
    auto* fs = kos::fs::g_fs_ptr;
    if (!fs) { action_ = Action::None; status_ = "No filesystem mounted"; return; }
    if (action != Action::NewFolder) {
        if (selected_ < 0 || static_cast<unsigned>(selected_) >= entry_count_) {
            action_ = Action::None; status_ = "Selection changed"; return;
        }
        const auto& entry = entries_[selected_];
        if (!fbname::Join(current_path_, entry.name, source, sizeof(source))) { status_ = "Path too long"; return; }
        if (kos::sys::IsProtectedPath(source)) { action_ = Action::None; status_ = "System folder is protected"; return; }
    }
    struct Mutation {
        Action action;
        const char* parent;
        const char* source;
        const char* target;
        const kos::fs::DirEntryV2* entry;
    } todo{action, current_path_, source, target,
           action == Action::NewFolder ? nullptr : entries_ + selected_};
    const int32_t result = kos::fs::WithMountedFilesystem([](kos::fs::Filesystem& disk, void* raw) {
        auto& m = *static_cast<Mutation*>(raw);
        if (m.entry && !BrowserEntryPresent(disk, m.parent, *m.entry)) return -4;
        if (m.action == Action::NewFolder) {
            if (disk.DirExists(m.target)) return -5;
            return disk.Mkdir(m.target, 0);
        }
        if (m.action == Action::Rename) return disk.Rename(m.source, m.target);
        if (m.action == Action::Delete) return disk.Remove(m.source);
        return -1;
    }, &todo);
    action_ = Action::None;
    RefreshEntries();
    status_ = result == 0 ? (action == Action::Delete ? "Deleted" :
                             action == Action::Rename ? "Renamed" : "Folder created")
             : result == -2 && action == Action::Delete ? "Folder is not empty"
             : result == -4 ? "Selection changed; select it again"
             : result == -5 ? "Folder already exists"
             : "Operation rejected by filesystem";
}

void FileBrowserComponent::CopySelection() {
    if (!MenuEnabled(Menu::Copy)) { status_ = "Select a file to copy"; return; }
    const auto& entry = entries_[selected_];
    if (entry.size > kCopyLimit) { status_ = "Copy limit: 1 MiB per file"; return; }
    if (!BrowserEntryPresent(*kos::fs::g_fs_ptr, current_path_, entry)) {
        RefreshEntries(); status_ = "Selection changed; select it again"; return;
    }
    const unsigned path_len = fbname::Length(current_path_);
    for (unsigned i = 0; i <= path_len; ++i) copy_dir_[i] = current_path_[i];
    copy_entry_ = entry;
    has_copy_ = true;
    status_ = "Copied. Open another folder and Paste.";
}

void FileBrowserComponent::Paste() {
    if (!MenuEnabled(Menu::Paste)) { status_ = "Nothing to paste here"; return; }
    char from[sizeof(current_path_)], to[sizeof(current_path_)];
    if (!fbname::Join(copy_dir_, copy_entry_.name, from, sizeof(from)) ||
        !fbname::Join(current_path_, copy_entry_.name, to, sizeof(to))) {
        status_ = "Path too long"; return;
    }
    if (kos::sys::IsProtectedPath(to)) { status_ = "System folder is protected"; return; }
    struct Copy {
        const char* source_dir;
        const char* dest_dir;
        const char* from;
        const char* to;
        const kos::fs::DirEntryV2& entry;
    } operation{copy_dir_, current_path_, from, to, copy_entry_};
    const int32_t result = kos::fs::WithMountedFilesystem([](kos::fs::Filesystem& disk, void* raw) {
        auto& c = *static_cast<Copy*>(raw);
        // Only FAT32 supports creating an empty file and publishing its data together.
        if (!disk.CanPublishDirectory()) return -5;
        if (!BrowserEntryPresent(disk, c.source_dir, c.entry)) return -2;
        struct Target { const char* leaf; unsigned len; bool exists; }
            target{c.entry.name, fbname::Length(c.entry.name), false};
        if (disk.EnumDirV2(c.dest_dir, [](const kos::fs::DirEntryV2* e, void* ctx) {
            auto& t = *static_cast<Target*>(ctx);
            t.exists = vfat::Equal(e->name, t.leaf, t.len) || vfat::Equal(e->shortName, t.leaf, t.len);
            return !t.exists;
        }, &target) < 0) return -1;
        if (target.exists) return -3;
        const auto size = c.entry.size;
        uint8_t empty = 0;
        auto* data = size ? static_cast<uint8_t*>(kos::memory::Heap::Alloc(size)) : &empty;
        if (!data) return -4;
        uint32_t found_size = 0;
        const bool ok = disk.ReadAt(c.from, 0, data, size ? size : 1, &found_size) == static_cast<int32_t>(size) &&
                        found_size == size &&
                        disk.WriteFileMode(c.to, data, size, false) == static_cast<int32_t>(size);
        if (size) kos::memory::Heap::Free(data);
        return ok ? 0 : -1;
    }, &operation);
    RefreshEntries();
    status_ = result == 0 ? "File pasted" : result == -2 ? "Source changed; copy it again" :
              result == -3 ? "Name already exists; nothing overwritten" :
              result == -4 ? "Not enough memory to copy" : result == -5 ? "Paste requires FAT32" : "Could not paste file";
}

bool FileBrowserComponent::IsProgram(const kos::fs::DirEntryV2& entry) const {
    if (entry.isDir) return false;
    if (kos::sys::IsIsolatedProgramName(entry.name)) return true;
    char command[32];
    return fbname::BinCommand(current_path_, entry.name, command, sizeof(command)) &&
           (fbname::Equal(command, "ide") || kos::sys::BundledCommand(command));
}

bool FileBrowserComponent::MenuEnabled(Menu action) const {
    const bool ready = kos::fs::g_fs_ptr && !list_error_;
    const bool writable = ready && !kos::sys::IsProtectedPath(current_path_);
    const bool selected = selected_ >= 0 && static_cast<unsigned>(selected_) < entry_count_;
    if (action == Menu::Refresh) return true;
    if (action == Menu::Paste) return writable && has_copy_;
    if (action == Menu::NewFolder) return writable;
    if (!ready || !selected) return false;
    const auto& e = entries_[selected_];
    if (action == Menu::Open) return e.isDir || kos::ui::ide::IsEditableFile(e.name) || IsProgram(e);
    if (action == Menu::Copy) return !e.isDir;
    if (!writable || (e.attr & 1u)) return false;
    char path[sizeof(current_path_)];
    return fbname::Join(current_path_, e.name, path, sizeof(path)) && !kos::sys::IsProtectedPath(path);
}

void FileBrowserComponent::ChooseMenu(int row) {
    if (row < 0 || row >= static_cast<int>(kMenuCount)) return;
    const auto action = static_cast<Menu>(row);
    if (!MenuEnabled(action)) return;
    switch (action) {
        case Menu::Open: OpenEntry(selected_); break;
        case Menu::Copy: CopySelection(); break;
        case Menu::Paste: Paste(); break;
        case Menu::Rename: StartAction(Action::Rename); break;
        case Menu::Delete: StartAction(Action::Delete); break;
        case Menu::NewFolder: StartAction(Action::NewFolder); break;
        case Menu::Refresh: RefreshEntries(); status_ = nullptr; break;
    }
}

int32_t FileBrowserComponent::RowAt(int mx, int my) const {
    for (unsigned i = 0; i < visible_count_; ++i)
        if (BrowserContains(item_rects_[i], mx, my)) return RowEntry(top_ + i);
    return -1;
}

bool FileBrowserComponent::HandleOverlay(const input::InputEvent& event) {
    using input::EventType;
    if (event.type != EventType::MousePress && event.type != EventType::MouseRelease &&
        event.type != EventType::MouseMove) return false;
    const int mx = event.mouse_data.x, my = event.mouse_data.y;
    const bool left = event.mouse_data.changed_button == 1u;
    const bool right = event.mouse_data.changed_button == 2u;
    const bool press = event.type == EventType::MousePress;
    const bool release = event.type == EventType::MouseRelease;
    if (action_ == Action::Delete) {
        if (event.type == EventType::MouseMove) return false;
        if (press && left) confirm_left_ = BrowserContains(delete_btn_, mx, my);
        if (release && left) {
            if (confirm_left_ && BrowserContains(delete_btn_, mx, my)) ApplyAction();
            else if (BrowserContains(cancel_btn_, mx, my)) { action_ = Action::None; status_ = "Cancelled"; }
            confirm_left_ = false;
        }
        return true;
    }
    if (release && left && menu_left_) {
        menu_left_ = false;
        if (menu_.open) ChooseMenu(kos_menu_release(&menu_, mx - static_cast<int>(client_.x),
                                                            my - static_cast<int>(client_.y)));
        return true;
    }
    if (press && right && action_ == Action::None && BrowserContains(list_area_, mx, my)) {
        last_clicked_ = -1;
        selected_ = RowAt(mx, my);
        if (selected_ == kParentRow) selected_ = -1;
        status_ = nullptr;
        const int row_h = client_.h >= kMenuCount * 18u ? 18 : 11;
        kos_menu_open(&menu_, mx - static_cast<int>(client_.x), my - static_cast<int>(client_.y),
                      client_.w < 148u ? client_.w : 148u, row_h, kMenuCount, client_.w, client_.h);
        return true;
    }
    if (!menu_.open) return false;
    const int row = kos_menu_item_at(&menu_, mx - static_cast<int>(client_.x), my - static_cast<int>(client_.y));
    if (event.type == EventType::MouseMove) {
        if (menu_.hover == row) return false;
        menu_.hover = row;
    }
    if (press && left) {
        menu_left_ = true;
        if (row < 0) kos_menu_close(&menu_);
        else menu_.pressed = menu_.hover = row;
    } else if (press && right) kos_menu_close(&menu_);
    return true;
}

bool FileBrowserComponent::HandleKey(uint8_t key) {
    if (menu_.open) {
        if (key == 27u) kos_menu_close(&menu_);
        else if (key == '\r' || key == '\n') {
            const int row = menu_.hover;
            kos_menu_close(&menu_);
            ChooseMenu(row);
        } else if (key == 0xf3u || key == 0xf4u) {
            const int n = menu_.rows, d = key == 0xf3u ? -1 : 1;
            menu_.hover = menu_.hover < 0 ? (d < 0 ? n - 1 : 0) : (menu_.hover + n + d) % n;
        }
        return true;
    }
    if (action_ != Action::None) {
        if (key == 27u) { action_ = Action::None; status_ = nullptr; }
        else if (key == '\r' || key == '\n') {
            if (action_ != Action::Delete) ApplyAction();
        } else if (action_ == Action::Delete) {
            if (key == 'y' || key == 'Y') ApplyAction();
            else if (key == 'n' || key == 'N') { action_ = Action::None; status_ = nullptr; }
        } else if (key == 8u) {
            if (input_size_) input_[--input_size_] = 0;
            status_ = nullptr;
        } else if (key == 21u) { // Ctrl+U clears the active name prompt.
            input_[input_size_ = 0] = 0;
            status_ = nullptr;
        } else if (key >= 32u && key <= 126u && input_size_ + 1u < sizeof(input_)) {
            input_[input_size_++] = static_cast<char>(key);
            input_[input_size_] = 0;
            status_ = nullptr;
        }
        return true;
    }
    if ((key == '\r' || key == '\n') && selected_ == kParentRow) { GoUp(); return true; }
    if ((key == '\r' || key == '\n') && selected_ >= 0) {
        const auto selected = selected_;
        selected_ = -1;
        OpenEntry(selected);
        return true;
    }
    if (key == 8u) { GoUp(); return true; }                          // Backspace
    if (key == 0xe5) { RefreshEntries(); return true; }              // F5
    if (key == 0xf3u || key == 0xf4u || key == 0xf1u || key == 0xf2u || key == 0xf7u || key == 0xf8u) {
        // Up, Down, Page Up, Page Down, Home, End move the selection
        const uint32_t count = RowCount();
        if (!count) return true;
        int32_t row = selected_ == -1 ? -1 : static_cast<int32_t>(EntryRow(selected_));
        const int32_t page = rows_shown_ > 1u ? static_cast<int32_t>(rows_shown_) - 1 : 1;
        if (key == 0xf3u) row = row < 0 ? 0 : row - 1;
        else if (key == 0xf4u) row = row + 1;
        else if (key == 0xf1u) row = row < 0 ? 0 : row - page;
        else if (key == 0xf2u) row = row < 0 ? page : row + page;
        else if (key == 0xf7u) row = 0;
        else row = static_cast<int32_t>(count) - 1;
        if (row < 0) row = 0;
        if (row >= static_cast<int32_t>(count)) row = static_cast<int32_t>(count) - 1;
        Select(RowEntry(static_cast<uint32_t>(row)));
        status_ = nullptr;
        return true;
    }
    if (key == 0xe2) { StartAction(Action::Rename); return true; } // F2
    if (key == 0xf9) { StartAction(Action::Delete); return true; } // Delete
    if (key == 3u) { CopySelection(); return true; } // Ctrl+C
    if (key == 22u) { Paste(); return true; } // Ctrl+V
    return false;
}

bool FileBrowserComponent::HandleMouseClick(int mx, int my) {
    uint32_t hitWin = 0;
    kos::ui::HitRegion hitRegion = kos::ui::HitRegion::None;
    if (!kos::ui::HitTestDetailed(mx, my, hitWin, hitRegion) || hitWin != GetWindowId()) return false;

    auto inRect = [](int px, int py, const kos::gfx::Rect& r) -> bool {
        return (px >= static_cast<int>(r.x) && px < static_cast<int>(r.x + r.w) &&
                py >= static_cast<int>(r.y) && py < static_cast<int>(r.y + r.h));
    };

    if (action_ != Action::None) return true;
    for (unsigned i = 0; i < 3; ++i) {
        if (!inRect(mx, my, action_btns_[i])) continue;
        StartAction(static_cast<Action>(i + 1u));
        return true;
    }
    status_ = nullptr;
    for (unsigned n = 0; n < NavCount; ++n) {
        if (!inRect(mx, my, nav_btns_[n])) continue;
        if (!NavEnabled(static_cast<Nav>(n))) return true;
        switch (static_cast<Nav>(n)) {
            case NavBack: GoBack(false); break;
            case NavForward: GoBack(true); break;
            case NavUp: GoUp(); break;
            case NavRefresh: RefreshEntries(); status_ = "Refreshed"; break;
            default: GoHome(); break;
        }
        return true;
    }

    for (uint32_t bi = 0; bi < kBookmarkCount; ++bi) {
        if (inRect(mx, my, sidebar_btns_[bi])) {
            NavigateTo(kBookmarks[bi].path);
            RefreshEntries();
            return true;
        }
    }

    // The scrollbar: a page up or down
    if (inRect(mx, my, scroll_track_)) {
        const int32_t page = rows_shown_ > 1u ? static_cast<int32_t>(rows_shown_) - 1 : 1;
        ScrollBy(my < static_cast<int>(scroll_track_.y + scroll_track_.h / 2u) ? -page : page);
        return true;
    }

    const int32_t row = RowAt(mx, my);
    if (row >= 0 || row == kParentRow) {
        const uint32_t now = kos::services::ServiceManager::UptimeMs();
        const bool doubled = row == last_clicked_ && now - last_click_ms_ <= 450u;
        selected_ = row;
        last_clicked_ = doubled ? -1 : row;
        last_click_ms_ = now;
        if (doubled) {
            if (row == kParentRow) GoUp();
            else OpenEntry(row);
        }
        return true;
    }
    last_clicked_ = -1;
    if (BrowserContains(list_area_, mx, my)) { selected_ = -1; return true; }
    return false;
}

void FileBrowserComponent::RenderOverlay() {
    cancel_btn_ = {}; delete_btn_ = {};
    auto button = [](const kos::gfx::Rect& r, const char* text, uint32_t color) {
        kos::gfx::Compositor::FillRect(r.x, r.y, r.w, r.h, color);
        const uint32_t text_w = fbname::Length(text) * 8u;
        const uint32_t offset = text_w < r.w ? (r.w - text_w) / 2u : 0u;
        DrawFileLabel(r.x + offset, r.y + (r.h - 8u) / 2u, text, r.w / 8u, theme::kTextPrimary);
    };
    if (action_ == Action::Delete && selected_ >= 0 && static_cast<unsigned>(selected_) < entry_count_) {
        const uint32_t w = client_.w > 370u ? 350u : client_.w - 12u;
        const uint32_t h = 68u;
        const uint32_t x = client_.x + (client_.w - w) / 2u, y = client_.y + (client_.h - h) / 2u;
        const uint32_t cols = (w - 16u) / 8u;
        kos::gfx::Compositor::FillRect(x + 2u, y + 3u, w, h, 0xFF090D15u);
        kos::gfx::Compositor::FillRect(x, y, w, h, theme::kSurface);
        DrawFrameRect(x, y, w, h, theme::kBorderStrong, theme::kBorder);
        kos::gfx::Compositor::FillRect(x + 1u, y + 1u, w - 2u, 16u, 0xFF482127u);
        DrawFileLabel(x + 8u, y + 5u, entries_[selected_].isDir ? "Delete folder?" : "Delete file?", cols, 0xFFFFC4B9u);
        DrawFileLabel(x + 8u, y + 21u, entries_[selected_].name, cols, theme::kTextPrimary);
        DrawFileLabel(x + 8u, y + 33u, "Permanent. Esc cancels.", cols, theme::kTextSecondary);
        const uint32_t bw = (w - 12u) / 2u;
        cancel_btn_ = {x + 4u, y + 46u, bw, 16u};
        delete_btn_ = {x + w - bw - 4u, y + 46u, bw, 16u};
        button(cancel_btn_, "Cancel", theme::kSurfaceRaised);
        button(delete_btn_, "Delete", 0xFF9B353Du);
        return;
    }
    if (!menu_.open) return;
    const uint32_t x = client_.x + menu_.x, y = client_.y + menu_.y;
    const uint32_t w = menu_.width, h = menu_.row_height * menu_.rows;
    kos::gfx::Compositor::FillRect(x, y, w, h, theme::kSurfaceRaised);
    DrawFrameRect(x, y, w, h, theme::kBorderStrong, theme::kBorder);
    const char* labels[kMenuCount] = {
        selected_ >= 0 && !entries_[selected_].isDir ? (IsProgram(entries_[selected_]) ? "Run" : "Edit in IDE") : "Open",
        "Copy file", "Paste", "Rename", "Delete...", "New folder", "Refresh"
    };
    for (unsigned i = 0; i < kMenuCount; ++i) {
        const bool available = MenuEnabled(static_cast<Menu>(i));
        const uint32_t ry = y + i * menu_.row_height;
        if (available && menu_.hover == static_cast<int>(i))
            kos::gfx::Compositor::FillRect(x + 1u, ry + 1u, w - 2u, menu_.row_height - 1u, theme::kTaskBtnFocused);
        DrawFileLabel(x + 7u, ry + (menu_.row_height - 8u) / 2u, labels[i], (w - 10u) / 8u,
                      !available ? 0xFF788392u : i == static_cast<unsigned>(Menu::Delete) ? 0xFFFFB8A7u : theme::kTextPrimary);
    }
}

// Toolbar icons, 12x12: '#' is ink. Up is Back transposed, Forward mirrored.
static const char* const kNavBackIcon[12] = {
    "............", ".....#......", "....##......", "...###......",
    "..##########", ".###########", ".###########", "..##########",
    "...###......", "....##......", ".....#......", "............"};
static const char* const kNavRefreshIcon[12] = {
    "....####..#.", "..##....###.", ".#.......##.", ".#......###.",
    "#...........", "#...........", "#..........#", "#..........#",
    ".#........#.", ".#........#.", "..##....##..", "....####...."};
static const char* const kNavHomeIcon[12] = {
    ".....##.....", "....####....", "...##..##...", "..##....##..",
    ".##......##.", "############", ".#........#.", ".#........#.",
    ".#..###...#.", ".#..#.#...#.", ".#..#.#...#.", ".####.#####."};

// mode 0: as drawn, 1: mirrored, 2: transposed
static void DrawBrowserIcon(uint32_t x, uint32_t y, const char* const* rows, int mode, uint32_t ink) {
    for (uint32_t r = 0; r < 12u; ++r)
        for (uint32_t c = 0; c < 12u; ++c) {
            const char px = mode == 2 ? rows[c][r] : rows[r][mode == 1 ? 11u - c : c];
            if (px == '#') kos::gfx::Compositor::FillRect(x + c, y + r, 1u, 1u, ink);
        }
}

void FileBrowserComponent::Render() {
    const uint32_t wid = GetWindowId();
    if (!wid) return;

    kos::gfx::WindowDesc d;
    if (!kos::ui::GetWindowDesc(wid, d)) return;

    if (needs_refresh_) RefreshEntries();

    constexpr uint32_t kBgA      = theme::kSurface;
    constexpr uint32_t kHdrBg    = 0xFF1A2130u;
    constexpr uint32_t kSideBg   = 0xFF121821u;
    constexpr uint32_t kSideAct  = theme::kTaskBtnFocused;
    constexpr uint32_t kPanel    = 0xFF141A24u;
    constexpr uint32_t kSelBg    = 0xFF27406Au;
    constexpr uint32_t kBorderHi = theme::kBorderStrong;
    constexpr uint32_t kBorderLo = theme::kBorder;
    constexpr uint32_t kFgDir    = 0xFFFBBF4Bu;
    constexpr uint32_t kFgFile   = theme::kTextPrimary;
    constexpr uint32_t kFgPath   = theme::kTextSecondary;
    constexpr uint32_t kFgText   = theme::kTextPrimary;
    constexpr uint32_t kShadow   = 0xFF0A0E15u;
    constexpr uint32_t kBtn      = theme::kSurfaceRaised;

    const uint32_t flags = kos::ui::GetWindowFlags(wid);
    const bool frameless = (flags & kos::ui::WF_Frameless) != 0u;
    const uint32_t cx = d.x + 1u;
    const uint32_t cy = d.y + (frameless ? 1u : (kos::ui::TitleBarHeight() + 1u));
    const uint32_t cw = (d.w > 2u) ? d.w - 2u : d.w;
    const uint32_t ch = frameless
        ? ((d.h > 2u) ? d.h - 2u : d.h)
        : ((d.h > kos::ui::TitleBarHeight() + 2u) ? (d.h - kos::ui::TitleBarHeight() - 2u) : 0u);
    visible_count_ = 0;
    for (auto& r : nav_btns_) r = {};
    for (auto& r : sidebar_btns_) r = {};
    for (auto& r : action_btns_) r = {};
    client_ = {}; list_area_ = {}; cancel_btn_ = {}; delete_btn_ = {}; scroll_track_ = {};
    if (cw < 120u || ch < 80u) return;
    client_ = {cx, cy, cw, ch};

    kos::gfx::Compositor::FillRect(cx, cy, cw, ch, kBgA);
    DrawFrameRect(cx, cy, cw, ch, kBorderHi, kBorderLo);

    // Navigation bar: Back, Forward, Up, Refresh, Home and the path
    const uint32_t hdrX = cx + 1u;
    const uint32_t hdrY = cy + 1u;
    const uint32_t hdrW = (cw > 2u) ? cw - 2u : cw;
    kos::gfx::Compositor::FillRect(hdrX, hdrY, hdrW, kNavHeight, kHdrBg);
    kos::gfx::Compositor::FillRect(hdrX, hdrY + kNavHeight, hdrW, 1, kBorderLo);
    constexpr uint32_t navW = 24u, navH = 20u;
    uint32_t nx = hdrX + 3u;
    for (unsigned n = 0; n < NavCount; ++n) {
        if (n == NavRefresh) nx += 4u;                       // Refresh and Home apart
        const bool on = NavEnabled(static_cast<Nav>(n));
        nav_btns_[n] = {nx, hdrY + 2u, navW, navH};
        kos::gfx::Compositor::FillRect(nx, hdrY + 2u, navW, navH, on ? kBtn : kHdrBg);
        if (on) {
            kos::gfx::Compositor::FillRect(nx, hdrY + 2u, navW, 1u, kBorderHi);
            kos::gfx::Compositor::FillRect(nx, hdrY + 2u + navH - 1u, navW, 1u, kBorderLo);
        }
        const uint32_t ink = on ? (n == NavHome ? kFgDir : kFgText) : 0xFF4A5568u;
        const uint32_t ix = nx + (navW - 12u) / 2u, iy = hdrY + 2u + (navH - 12u) / 2u;
        if (n == NavBack) DrawBrowserIcon(ix, iy, kNavBackIcon, 0, ink);
        else if (n == NavForward) DrawBrowserIcon(ix, iy, kNavBackIcon, 1, ink);
        else if (n == NavUp) DrawBrowserIcon(ix, iy, kNavBackIcon, 2, ink);
        else if (n == NavRefresh) DrawBrowserIcon(ix, iy, kNavRefreshIcon, 0, ink);
        else DrawBrowserIcon(ix, iy, kNavHomeIcon, 0, ink);
        nx += navW + 2u;
    }
    // The path, in a field filling the rest of the bar
    const uint32_t pathBoxX = nx + 4u;
    if (hdrX + hdrW > pathBoxX + 24u) {
        const uint32_t pathBoxW = hdrX + hdrW - pathBoxX - 4u;
        kos::gfx::Compositor::FillRect(pathBoxX, hdrY + 3u, pathBoxW, navH - 2u, kPanel);
        DrawFrameRect(pathBoxX, hdrY + 3u, pathBoxW, navH - 2u, kBorderLo, kBorderHi);
        // The address bar keeps the canonical path; rows use account labels.
        const uint32_t cols = (pathBoxW - 12u) / 8u;
        const uint32_t len = fbname::Length(current_path_);
        // A long path shows its end, where the current folder is
        const char* shown = current_path_;
        if (len > cols && cols > 3u) {
            shown = current_path_ + (len - cols + 3u);
            while ((static_cast<uint8_t>(*shown) & 0xC0u) == 0x80u) ++shown;   // whole characters
            DrawText8x8Shadowed(pathBoxX + 6u, hdrY + 8u, "...", kFgPath, 0);
            DrawFileLabel(pathBoxX + 30u, hdrY + 8u, shown, cols - 3u, kFgText, kShadow);
        } else DrawFileLabel(pathBoxX + 6u, hdrY + 8u, shown, cols, kFgText, kShadow);
    }

    const uint32_t toolbarY = hdrY + kNavHeight + 1u;
    const uint32_t toolbarH = hdrW >= 226u ? 18u : 0u;
    if (toolbarH) {
        const char* labels[] = {"+ New folder", "Rename", "Delete"};
        const uint32_t widths[] = {104, 64, 64};
        uint32_t x = hdrX + 3u;
        for (unsigned i = 0; i < 3; ++i) {
            action_btns_[i] = {x, toolbarY + 1u, widths[i], toolbarH - 3u};
            kos::gfx::Compositor::FillRect(x, toolbarY + 1u, widths[i], toolbarH - 3u, kBtn);
            DrawText8x8Shadowed(x + 6u, toolbarY + 5u, labels[i], i == 2 ? 0xFFFFB8A7u : kFgText, kShadow);
            x += widths[i] + 3u;
        }
        kos::gfx::Compositor::FillRect(hdrX, toolbarY + toolbarH - 1u, hdrW, 1, kBorderLo);
    }
    const uint32_t bodyY = toolbarY + toolbarH;
    const uint32_t bodyH = (cy + ch > bodyY + 2u) ? (cy + ch - bodyY - 2u) : 0u;
    if (bodyH == 0u) return;

    const uint32_t sideW = (cw > kSidebarWidth + 60u) ? kSidebarWidth : (cw / 4u);
    const uint32_t sideX = cx + 1u;
    kos::gfx::Compositor::FillRect(sideX, bodyY, sideW, bodyH, kSideBg);
    kos::gfx::Compositor::FillRect(sideX + sideW, bodyY, 1, bodyH, kBorderLo);

    {
        const char* lbl = "PLACES";
        for (uint32_t i = 0; lbl[i] && 8u * (i + 1u) + 4u <= sideW; ++i) {
            kos::gfx::Compositor::DrawGlyph8x8(sideX + 4u + i * 8u, bodyY + 3u,
                kos::gfx::kFont8x8Basic[lbl[i] - 32], kBorderHi, 0);
        }
    }

    const uint32_t sideItemY = bodyY + 13u;
    const uint32_t sideMaxChars = (sideW > 8u) ? (sideW - 8u) / 8u : 0u;
    for (uint32_t bi = 0; bi < kBookmarkCount; ++bi) {
        const uint32_t bY = sideItemY + bi * (kRowHeight + 2u);
        if (bY + kRowHeight + 2u > bodyY + bodyH) break;
        sidebar_btns_[bi] = {sideX, bY, sideW, kRowHeight + 2u};
        const char* bp = kBookmarks[bi].path;
        const bool active = fbname::Equal(current_path_, bp);
        if (active) {
            kos::gfx::Compositor::FillRect(sideX, bY, sideW, kRowHeight + 2u, kSideAct);
            kos::gfx::Compositor::FillRect(sideX, bY, 2u, kRowHeight + 2u, kFgDir);
        }
        const char* lbl = kBookmarks[bi].label;
        for (uint32_t i = 0; lbl[i] && i < sideMaxChars; ++i) {
            kos::gfx::Compositor::DrawGlyph8x8(sideX + 6u + i * 8u, bY + 2u,
                kos::gfx::kFont8x8Basic[lbl[i] - 32], active ? kFgText : kFgPath, 0);
        }
    }

    const uint32_t mainX = sideX + sideW + 1u;
    const uint32_t mainW = (cx + cw > mainX + 4u) ? (cx + cw - mainX - 2u) : 0u;
    if (mainW < 40u) return;
    kos::gfx::Compositor::FillRect(mainX, bodyY, mainW, bodyH, kPanel);
    kos::gfx::Compositor::FillRect(mainX, bodyY, mainW, 1, kBorderHi);

    // The list fills the panel; a scrollbar appears when it does not fit
    constexpr uint32_t statusH = 23u;
    constexpr uint32_t listHeadH = 15u;
    const uint32_t listH = bodyH > statusH + listHeadH ? bodyH - statusH - listHeadH : 0u;
    uint32_t fit = listH / kRowHeight;
    if (fit > kMaxVisibleRows) fit = kMaxVisibleRows;
    rows_shown_ = fit ? fit : 1u;
    const uint32_t rowCount = RowCount();
    const bool scrolls = rowCount > fit && fit;
    constexpr uint32_t scrollW = 10u;
    const uint32_t rowsW = scrolls ? mainW - scrollW : mainW;
    ScrollBy(0);                                     // keep top_ in range after a resize

    const uint32_t listY = bodyY + listHeadH;
    list_area_ = {mainX, listY, rowsW, listH};
    kos::gfx::Compositor::FillRect(mainX, bodyY + 1u, mainW, listHeadH - 1u, kHdrBg);
    DrawFileLabel(mainX + 28u, bodyY + 4u, "Name", (mainW - 30u) / 8u, kFgPath);
    const bool showSize = rowsW >= 146u;
    if (showSize) DrawFileLabel(mainX + rowsW - 40u, bodyY + 4u, "Size", 4, kFgPath);

    const uint32_t nameReserve = showSize ? 86u : 32u;
    const uint32_t maxNameCh = rowsW > nameReserve ? (rowsW - nameReserve) / 8u : 0u;

    for (uint32_t ri = 0; ri < fit; ++ri) {
        const int32_t ei = RowEntry(top_ + ri);
        const uint32_t ry = listY + ri * kRowHeight;
        item_rects_[ri] = {0, 0, 0, 0};
        if (ei == -1) continue;
        visible_count_ = ri + 1u;
        const bool isSelected = selected_ == ei;
        const bool parent = ei == kParentRow;
        const bool isDir = parent || entries_[ei].isDir;
        const uint32_t rowBg = isSelected ? kSelBg : ((top_ + ri) & 1u ? 0xFF192338u : 0xFF111C2Cu);
        kos::gfx::Compositor::FillRect(mainX, ry, rowsW, kRowHeight, rowBg);
        kos::gfx::Compositor::FillRect(mainX, ry + kRowHeight - 1, rowsW, 1, 0xFF1A2640u);
        if (isSelected) kos::gfx::Compositor::FillRect(mainX, ry, 2u, kRowHeight - 1u, 0xFF81C9FFu);
        item_rects_[ri] = {mainX, ry, rowsW, kRowHeight};

        const bool editable = !isDir && kos::ui::ide::IsEditableFile(entries_[ei].name);
        const uint32_t ix = mainX + 6u, iy = ry + 2u;
        if (isDir) {
            kos::gfx::Compositor::FillRect(ix, iy, 5u, 2u, 0xFFFFD071u);
            kos::gfx::Compositor::FillRect(ix, iy + 2u, 12u, 6u, kFgDir);
            if (parent) {                              // an arrow up on the folder
                kos::gfx::Compositor::FillRect(ix + 5u, iy + 3u, 2u, 5u, rowBg);
                kos::gfx::Compositor::FillRect(ix + 4u, iy + 4u, 4u, 1u, rowBg);
            }
        } else {
            const uint32_t ink = editable ? 0xFF7ACBD7u : 0xFF8DA0BBu;
            kos::gfx::Compositor::FillRect(ix + 2u, iy, 6u, 8u, ink);
            kos::gfx::Compositor::FillRect(ix + 8u, iy + 2u, 2u, 6u, ink);
            kos::gfx::Compositor::FillRect(ix + 4u, iy + 4u, 4u, 1u, rowBg);
            if (editable) kos::gfx::Compositor::FillRect(ix + 4u, iy + 6u, 4u, 1u, rowBg);
        }

        if (parent) {
            DrawFileLabel(mainX + 28u, ry + 2u, "..", maxNameCh, kFgDir, kShadow);
            if (showSize) DrawFileLabel(mainX + rowsW - 8u * 6u - 4u, ry + 2u, "parent", 6, 0xFF6A8AA8u);
            continue;
        }
        const uint32_t fgCol = isDir ? kFgDir : editable ? 0xFFA6E4EDu : kFgFile;
        DrawFileLabel(mainX + 28u, ry + 2u, EntryLabel(entries_[ei]),
                      maxNameCh, fgCol, kShadow);

        if (showSize && !isDir) {
            char szBuf[12]; uint32_t sp = 0;
            const uint32_t sz = entries_[ei].size;
            if (sz >= 1024u * 1024u) {
                BufPutDec(szBuf, sizeof(szBuf), sp, sz / (1024u * 1024u));
                BufPutStr(szBuf, sizeof(szBuf), sp, "MB");
            } else if (sz >= 1024u) {
                BufPutDec(szBuf, sizeof(szBuf), sp, sz / 1024u);
                BufPutChar(szBuf, sizeof(szBuf), sp, 'K');
            } else {
                BufPutDec(szBuf, sizeof(szBuf), sp, sz);
                BufPutChar(szBuf, sizeof(szBuf), sp, 'B');
            }
            szBuf[sp] = 0;
            const uint32_t szTW = sp * 8u;
            const uint32_t szX = (mainX + rowsW > szTW + 4u) ? (mainX + rowsW - szTW - 4u) : (mainX + rowsW);
            for (uint32_t i = 0; szBuf[i]; ++i) {
                kos::gfx::Compositor::DrawGlyph8x8(szX + i * 8u, ry + 2u,
                    kos::gfx::kFont8x8Basic[szBuf[i] - 32], 0xFF6A8AA8u, 0);
            }
        }
    }

    if (scrolls) {
        const uint32_t sx = mainX + rowsW;
        const uint32_t trackH = fit * kRowHeight;
        scroll_track_ = {sx, listY, scrollW, trackH};
        kos::gfx::Compositor::FillRect(sx, listY, scrollW, trackH, 0xFF10151Du);
        uint32_t thumbH = trackH * fit / rowCount;
        if (thumbH < 12u) thumbH = 12u;
        const uint32_t room = trackH > thumbH ? trackH - thumbH : 0u;
        const uint32_t maxTop = rowCount - fit;
        const uint32_t thumbY = listY + (maxTop ? room * top_ / maxTop : 0u);
        kos::gfx::Compositor::FillRect(sx + 2u, thumbY, scrollW - 4u, thumbH, 0xFF9BAFC7u);
    }

    const uint32_t statusCols = (mainW - 8u) / 8u;
    if ((!kos::fs::g_fs_ptr || list_error_ || entry_count_ == 0) && bodyH >= statusH + 15u) {
        const char* msg = !kos::fs::g_fs_ptr ? "No disk" :
                          list_error_ ? "Cannot list folder" : "Empty directory";
        DrawFileLabel(mainX + 28u, listY + 2u + (HasParent() ? kRowHeight : 0u), msg, statusCols, kFgPath);
    }
    if (bodyH >= statusH) {
        const uint32_t infoY = bodyY + bodyH - statusH;
        const uint32_t textX = mainX + 4u;
        kos::gfx::Compositor::FillRect(mainX, infoY, mainW, statusH, kHdrBg);
        if (action_ == Action::NewFolder || action_ == Action::Rename) {
            DrawFileLabel(textX, infoY + 2u, status_ ? status_ :
                action_ == Action::Rename ? "Rename: Enter / Esc / Ctrl+U" : "New folder: Enter / Esc", statusCols, kFgPath);
            const uint32_t offset = input_size_ > statusCols ? input_size_ - statusCols : 0u;
            DrawText8x8ShadowedN(textX, infoY + 12u, input_ + offset, statusCols, kFgText, 0);
        } else if (status_) DrawFileLabel(textX, infoY + 2u, status_, statusCols, kFgDir);
        else if (selected_ >= 0 && static_cast<unsigned>(selected_) < entry_count_) {
            const auto& entry = entries_[selected_];
            const char* label = EntryLabel(entry);
            DrawFileLabel(textX, infoY + 2u, label, statusCols, kFgText);
            char alias[24]; uint32_t n = 0;
            BufPutStr(alias, sizeof(alias), n, label != entry.name ? "UID: " : "8.3: ");
            BufPutStr(alias, sizeof(alias), n, label != entry.name ? entry.name : entry.shortName);
            alias[n] = 0;
            DrawFileLabel(textX, infoY + 12u, alias, statusCols, kFgPath);
        } else {
            char info[32]; uint32_t n = 0;
            BufPutDec(info, sizeof(info), n, entry_count_);
            BufPutStr(info, sizeof(info), n, has_more_ ? "+ items (limit 128)" : " item(s)");
            info[n] = 0;
            DrawFileLabel(textX, infoY + 2u, info, statusCols, kFgPath);
            DrawFileLabel(textX, infoY + 12u, has_copy_ ? "Right click to paste" : "Right click for actions",
                          statusCols, kFgPath);
        }
    }
    RenderOverlay();
    ClearRedrawFlag();
#ifdef KOS_VFAT_READ_TEST
    RunVfatExplorerProbe(*this);
#endif
}

bool FileBrowserComponent::OnInputEvent(const input::InputEvent& event) {
    bool handled = HandleOverlay(event);
    if (!handled && event.type == input::EventType::MousePress && event.mouse_data.changed_button == 1u)
        handled = HandleMouseClick(event.mouse_data.x, event.mouse_data.y);
    else if (event.type == input::EventType::KeyPress)
        handled = HandleKey(static_cast<uint8_t>(event.key_data.key_code));
    else if (!handled && event.type == input::EventType::MouseScroll && action_ == Action::None &&
             !menu_.open && event.scroll_data.dy) {
        const uint32_t before = top_;
        ScrollBy(-3 * event.scroll_data.dy);        // three rows a notch
        handled = top_ != before;
    }
    if (handled) { InvalidateContent(); kos::ui::InvalidateWindow(GetWindowId()); }
    return handled;
}

void FileBrowserComponent::OnFocusChanged(bool focused) {
    if (!focused && (action_ != Action::None || menu_.open)) {
        action_ = Action::None;
        kos_menu_close(&menu_);
        status_ = nullptr;
        InvalidateContent();
    }
}

bool FileBrowserComponent::OnCloseRequested() {
    kos::memory::Heap::Free(entries_);
    entries_ = nullptr;
    entry_count_ = visible_count_ = 0;
    selected_ = -1;
    needs_refresh_ = true;
    action_ = Action::None;
    kos_menu_close(&menu_);
    has_copy_ = confirm_left_ = menu_left_ = false;
    last_clicked_ = -1;
    status_ = nullptr;
    return false; // proceed with the framework's normal close
}

void FileBrowserComponent::OnWindowResized(uint32_t width, uint32_t height) {
    (void)width;
    (void)height;
    kos_menu_close(&menu_);
    confirm_left_ = false;
    last_clicked_ = -1;
    if (action_ == Action::None) selected_ = -1;
    InvalidateContent();
}

// ============================================================================
// Process Monitor Component
// ============================================================================

void ProcessMonitorComponent::Render() {
    const uint32_t window_id = GetWindowId();
    if (!window_id) return;
    // The window is made anew when it is opened again after being closed
    if (!initialized_ || bound_window_ != window_id) {
        kos::ui::ProcessViewer::Initialize(window_id);
        bound_window_ = window_id;
        initialized_ = true;
        refresh_counter_ = kos::services::ServiceManager::UptimeMs();
    } else {
        const uint32_t nowMs = kos::services::ServiceManager::UptimeMs();
        if (nowMs == 0u || (nowMs - refresh_counter_) >= 1000u) {
            kos::ui::ProcessViewer::RefreshProcessList();
            refresh_counter_ = nowMs;
        }
    }
    kos::ui::ProcessViewer::Render();
    ClearRedrawFlag();
}

bool ProcessMonitorComponent::OnInputEvent(const input::InputEvent& event) {
    if (!initialized_ || bound_window_ != GetWindowId()) return false;
    bool used = false;
    if (event.type == input::EventType::KeyPress) {
        used = kos::ui::ProcessViewer::OnKeyDown(static_cast<int8_t>(event.key_data.key_code & 0xFFu));
    } else if (event.type == input::EventType::MousePress && (event.mouse_data.changed_button == 1u)) {
        used = kos::ui::ProcessViewer::OnMouseDown(event.mouse_data.x, event.mouse_data.y);
    } else if (event.type == input::EventType::MouseScroll) {
        used = kos::ui::ProcessViewer::OnWheel(-3 * event.scroll_data.dy);
    }
    if (used) {
        InvalidateContent();
        kos::ui::InvalidateWindow(GetWindowId());
    }
    return used;
}

void ProcessMonitorComponent::OnWindowResized(uint32_t width, uint32_t height) {
    (void)width;
    (void)height;
    InvalidateContent();
}

// ============================================================================
// Mouse Diagnostic Component
// ============================================================================

void MouseDiagnosticComponent::Render() {
    const uint32_t wid = GetWindowId();
    if (!wid) return;

    kos::gfx::WindowDesc d;
    if (!kos::ui::GetWindowDesc(wid, d)) return;

    int mx, my; uint8_t mb; kos::ui::GetMouseState(mx, my, mb);

    uint32_t pk_now = kos::drivers::mouse::g_mouse_packets;
    if (pk_now != last_seen_packets_) {
        last_seen_packets_ = pk_now;
        event_flash_frames_ = 15;
    } else if (event_flash_frames_ > 0) {
        --event_flash_frames_;
    }

    char buf[64];
    int bi = 0;
    auto putc = [&](char c){ if (bi < (int)sizeof(buf)-1) buf[bi++] = c; };
    auto writeDec = [&](uint32_t v){
        char tmp[16]; int n = 0;
        if (v == 0) { tmp[n++] = '0'; }
        else {
            char r[16]; int ri = 0;
            while (v && ri < 16) { r[ri++] = char('0' + (v % 10)); v /= 10; }
            while (ri) tmp[n++] = r[--ri];
        }
        for (int i = 0; i < n; ++i) putc(tmp[i]);
    };

    putc('x'); putc(':'); putc(' '); writeDec((uint32_t)mx);
    putc(' '); putc(' '); putc('y'); putc(':'); putc(' '); writeDec((uint32_t)my);
    buf[bi] = 0;

    const uint32_t th = kos::ui::TitleBarHeight();
    const uint32_t padX = 6u;
    const uint32_t padY = 6u;
    uint32_t tx = d.x + padX;
    uint32_t ty = d.y + th + padY;
    uint32_t availW = (d.w > padX*2 ? d.w - padX*2 : d.w);
    uint32_t availH = (d.h > th + padY*2 ? d.h - th - padY*2 : 0);
    if (availH > 0) kos::gfx::Compositor::FillRect(tx, ty, availW, (availH < 24 ? availH : 24), d.bg);
    uint32_t maxChars = (availW / 8u);
    for (uint32_t i = 0; buf[i] && i < maxChars; ++i) {
        char ch = buf[i]; if (ch < 32 || ch > 127) ch = '?';
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[ch - 32];
        kos::gfx::Compositor::DrawGlyph8x8(tx + i*8, ty, glyph, 0xFFFFFFFFu, d.bg);
    }

    bi = 0;
    putc('b'); putc('t'); putc('n'); putc(':'); putc(' ');
    bool left = (mb & 1u) != 0; bool right = (mb & 2u) != 0; bool middle = (mb & 4u) != 0;
    putc(left ? 'L' : 'l'); putc(middle ? 'M' : 'm'); putc(right ? 'R' : 'r');
    putc(' '); putc(' '); putc('p'); putc('k'); putc(':'); putc(' ');
    writeDec(pk_now);
    putc(' '); putc(' '); putc('s'); putc('r'); putc('c'); putc(':'); putc(' ');
    const char* src = (::kos::g_mouse_input_source == 2 ? "POLL" : (::kos::g_mouse_input_source == 1 ? "IRQ" : "-"));
    for (const char* s = src; *s; ++s) putc(*s);
    putc(' '); putc(' '); putc('c'); putc('f'); putc('g'); putc(':');
    putc('0'); putc('x');
    auto& ps2 = ::kos::drivers::ps2::PS2Controller::Instance();
    uint8_t cfg = ps2.ReadConfig();
    const char* hex = "0123456789ABCDEF";
    putc(hex[(cfg >> 4) & 0xF]); putc(hex[cfg & 0xF]);
    if (event_flash_frames_ > 0) { putc(' '); putc(' '); putc('E'); putc('V'); putc('T'); }
    buf[bi] = 0;

    uint32_t ty2 = ty + 10;
    for (uint32_t i = 0; buf[i] && i < maxChars; ++i) {
        char ch = buf[i]; if (ch < 32 || ch > 127) ch = '?';
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[ch - 32];
        kos::gfx::Compositor::DrawGlyph8x8(tx + i*8, ty2, glyph, 0xFFB0B0B0u, d.bg);
    }
}

bool MouseDiagnosticComponent::OnInputEvent(const input::InputEvent& event) {
    if (event.type == input::EventType::MouseMove ||
        event.type == input::EventType::MousePress ||
        event.type == input::EventType::MouseRelease) {
        event_flash_frames_ = 15;
        return true;
    }
    return false;
}

// ============================================================================
// App Menu Component
// ============================================================================

namespace {
// Client area of a framed window (below the title bar)
bool MenuClientRect(uint32_t wid, uint32_t& cx, uint32_t& cy, uint32_t& cw, uint32_t& ch) {
    kos::gfx::WindowDesc d;
    if (!wid || !kos::ui::GetWindowDesc(wid, d)) return false;
    const uint32_t tb = kos::ui::TitleBarHeight();
    if (d.w < 4 || d.h < tb + 4) return false;
    cx = d.x + 1; cy = d.y + tb + 1;
    cw = d.w - 2; ch = d.h - tb - 2;
    return true;
}
}

namespace {
constexpr const char* kSessionLabels[] = {"Log out", "Restart", "Shut down"};

char LowerAscii(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }
}

bool AppMenuComponent::Matches(const char* text, const char* query) {
    if (!query || !query[0]) return true;
    if (!text) return false;
    for (uint32_t i = 0; text[i]; ++i) {
        uint32_t k = 0;
        while (query[k] && text[i + k] && LowerAscii(text[i + k]) == LowerAscii(query[k])) ++k;
        if (!query[k]) return true;
    }
    return false;
}

void AppMenuComponent::SetAppList(const DesktopAppEntry* apps, uint32_t count) {
    if (!apps || count > kMaxApps) return;
    for (uint32_t i = 0; i < count; ++i) apps_[i] = apps[i];
    app_count_ = count;
    query_len_ = 0;
    query_[0] = 0;
    selection_pending_ = close_pending_ = false;
    session_action_ = SessionAction::None;
    pressed_index_ = pressed_button_ = hover_button_ = -1;
    Filter();
}

void AppMenuComponent::Filter() {
    shown_count_ = 0;
    for (uint32_t i = 0; i < app_count_; ++i)
        if (Matches(apps_[i].name, query_) || Matches(apps_[i].comment, query_)) shown_[shown_count_++] = (uint8_t)i;
    highlighted_index_ = 0;
}

int32_t AppMenuComponent::ItemAt(int32_t mx, int32_t my) const {
    uint32_t cx, cy, cw, ch;
    if (!MenuClientRect(GetWindowId(), cx, cy, cw, ch)) return -1;
    const int32_t top = (int32_t)(cy + kSearchHeight + kPadding);
    if (mx < (int32_t)cx || mx >= (int32_t)(cx + cw) || my < top) return -1;
    const uint32_t idx = (uint32_t)(my - top) / kItemHeight;
    if (idx >= shown_count_) return -1;
    if (top + (int32_t)((idx + 1) * kItemHeight) > (int32_t)(cy + ch - kFooterHeight)) return -1;
    return (int32_t)idx;
}

bool AppMenuComponent::SessionButtonRect(SessionAction a, int32_t& x, int32_t& y, uint32_t& w, uint32_t& h) const {
    if (a == SessionAction::None) return false;
    uint32_t cx, cy, cw, ch;
    if (!MenuClientRect(GetWindowId(), cx, cy, cw, ch) || ch < kFooterHeight || cw < 16u) return false;
    const uint32_t i = (uint32_t)a - 1u;
    const uint32_t gap = 6u, bw = (cw - 8u - (kButtons - 1u) * gap) / kButtons;
    x = (int32_t)(cx + 4u + i * (bw + gap));
    y = (int32_t)(cy + ch - kFooterHeight + 5u);
    w = bw;
    h = kFooterHeight - 10u;
    return true;
}

int32_t AppMenuComponent::ButtonAt(int32_t mx, int32_t my) const {
    for (uint32_t i = 0; i < kButtons; ++i) {
        int32_t x, y;
        uint32_t w, h;
        if (SessionButtonRect((SessionAction)(i + 1u), x, y, w, h) &&
            mx >= x && mx < x + (int32_t)w && my >= y && my < y + (int32_t)h) return (int32_t)i;
    }
    return -1;
}

void AppMenuComponent::Render() {
    uint32_t cx, cy, cw, ch;
    if (!MenuClientRect(GetWindowId(), cx, cy, cw, ch)) return;

    kos::gfx::Compositor::FillRect(cx, cy, cw, ch, theme::kSurface);

    // The search field: what was typed, or a hint
    {
        const uint32_t fx = cx + 6u, fy = cy + 5u, fw = cw > 12u ? cw - 12u : cw, fh = kSearchHeight - 10u;
        kos::gfx::Compositor::FillRect(fx, fy, fw, fh, theme::kAccent);
        kos::gfx::Compositor::FillRect(fx + 1u, fy + 1u, fw - 2u, fh - 2u, theme::kSurfaceHover);
        // A small magnifier
        const uint32_t gx = fx + 7u, gy = fy + 5u;
        kos::gfx::Compositor::FillRect(gx + 1u, gy, 4u, 1u, theme::kTextSecondary);
        kos::gfx::Compositor::FillRect(gx + 1u, gy + 5u, 4u, 1u, theme::kTextSecondary);
        kos::gfx::Compositor::FillRect(gx, gy + 1u, 1u, 4u, theme::kTextSecondary);
        kos::gfx::Compositor::FillRect(gx + 5u, gy + 1u, 1u, 4u, theme::kTextSecondary);
        for (uint32_t k = 0; k < 4u; ++k)
            kos::gfx::Compositor::FillRect(gx + 5u + k, gy + 5u + k, 2u, 1u, theme::kTextSecondary);
        const uint32_t tx = gx + 16u, ty = fy + (fh - 8u) / 2u;
        const uint32_t room = fw > 40u ? (fw - 40u) / 8u : 1u;
        if (query_len_) {
            const uint32_t first = query_len_ > room ? query_len_ - room : 0u;   // the end stays in view
            DrawText8x8ShadowedN(tx, ty, query_ + first, room, theme::kTextPrimary, 0);
            const uint32_t caret = tx + (query_len_ - first) * 8u + 1u;
            kos::gfx::Compositor::FillRect(caret, ty - 1u, 1u, 10u, theme::kTextPrimary);
        } else {
            kos::gfx::Compositor::FillRect(tx, ty - 1u, 1u, 10u, theme::kTextPrimary);
            DrawText8x8Shadowed(tx + 4u, ty, "Type to search", theme::kTextMuted, 0);
        }
    }

    const uint32_t listTop = cy + kSearchHeight + kPadding;
    const uint32_t listBottom = cy + ch - kFooterHeight;
    if (app_count_ == 0) {
        DrawText8x8Shadowed(cx + 10, listTop + 8, "No applications in /usr/share/desktop", theme::kTextMuted, 0);
    } else if (shown_count_ == 0) {
        DrawText8x8Shadowed(cx + 10, listTop + 8, "No application matches", theme::kTextMuted, 0);
    }

    const uint32_t textX = cx + 4u + 10u + kIconSize + 10u;
    const uint32_t maxChars = (cx + cw > textX + 8u) ? (cx + cw - textX - 8u) / 8u : 1u;
    uint32_t y = listTop;
    for (uint32_t i = 0; i < shown_count_ && y + kItemHeight <= listBottom; ++i, y += kItemHeight) {
        const DesktopAppEntry& app = apps_[shown_[i]];
        const bool hi = (i == highlighted_index_);
        const uint32_t ix = cx + 4, iw = cw > 8 ? cw - 8 : cw;
        if (hi) {
            kos::gfx::Compositor::FillRect(ix, y + 1, iw, kItemHeight - 2, theme::kTaskBtnFocused);
            kos::gfx::Compositor::FillRect(ix, y + 1, 3, kItemHeight - 2, theme::kAccent);
        }
        // The application's own picture, as on the desktop; else its letter
        const uint32_t bx = ix + 10, by = y + (kItemHeight - kIconSize) / 2;
        if (!desktop_icons::DrawSmall(app.name, bx, by, kIconSize)) {
            kos::gfx::Compositor::FillRect(bx, by, kIconSize, kIconSize, hi ? theme::kAccent : theme::kSurfaceHover);
            const char letter[2] = { app.name[0], 0 };
            DrawText8x8Shadowed(bx + (kIconSize - 8u) / 2u, by + (kIconSize - 8u) / 2u, letter, 0xFFFFFFFFu, 0);
        }
        const bool two = app.comment[0] != 0;
        DrawText8x8ShadowedN(textX, y + (two ? 5u : 12u), app.name, maxChars, hi ? 0xFFFFFFFFu : theme::kTextPrimary, 0);
        if (two)
            DrawText8x8ShadowedN(textX, y + 18u, app.comment, maxChars, hi ? theme::kTextSecondary : theme::kTextMuted, 0);
    }

    // The session's buttons
    kos::gfx::Compositor::FillRect(cx, listBottom, cw, 1, theme::kBorder);
    for (uint32_t i = 0; i < kButtons; ++i) {
        int32_t bx, by;
        uint32_t bw, bh;
        if (!SessionButtonRect((SessionAction)(i + 1u), bx, by, bw, bh)) continue;
        const bool hot = (int32_t)i == hover_button_;
        const bool down = (int32_t)i == pressed_button_;
        kos::gfx::Compositor::FillRect((uint32_t)bx, (uint32_t)by, bw, bh, hot ? theme::kAccent : theme::kBorder);
        kos::gfx::Compositor::FillRect((uint32_t)bx + 1u, (uint32_t)by + 1u, bw - 2u, bh - 2u,
                                       down ? theme::kTaskBtnFocused : hot ? theme::kSurfaceHover : theme::kSurface);
        // A mark for each: an arrow out of a door, a circle arrow, the power sign
        const uint32_t mx = (uint32_t)bx + 6u, my = (uint32_t)by + (bh - 10u) / 2u;
        const uint32_t ink = i == 2u ? 0xFFE0605Au : i == 1u ? 0xFFE0B050u : theme::kTextSecondary;
        auto px = [&](uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
            kos::gfx::Compositor::FillRect(mx + dx, my + dy, w, h, ink);
        };
        if (i == 0u) {            // door and arrow
            px(0, 0, 5, 1); px(0, 9, 5, 1); px(0, 0, 1, 10);
            px(3, 4, 6, 2); px(7, 2, 1, 6); px(8, 3, 1, 4);
        } else {                   // a ring open at the top
            px(2, 2, 1, 6); px(7, 2, 1, 6); px(3, 8, 4, 1); px(3, 1, 1, 1); px(6, 1, 1, 1);
            if (i == 2u) px(4, 0, 2, 5);              // power: a bar in the gap
            else { px(6, 0, 3, 1); px(8, 0, 1, 3); }  // restart: an arrow head
        }
        const char* label = kSessionLabels[i];
        uint32_t len = 0;
        while (label[len]) ++len;
        const uint32_t room = bw > 24u ? (bw - 22u) / 8u : 0u;
        if (len > room) len = room;
        const uint32_t lx = (uint32_t)bx + 18u + (bw > 22u + len * 8u ? (bw - 22u - len * 8u) / 2u : 0u);
        DrawText8x8ShadowedN(lx, (uint32_t)by + (bh - 8u) / 2u, label, len, hot ? 0xFFFFFFFFu : theme::kTextPrimary, 0);
    }

    ClearRedrawFlag();
}

bool AppMenuComponent::OnInputEvent(const input::InputEvent& event) {
    if (!GetWindowId()) return false;

    if (event.type == input::EventType::MouseMove) {
        const int32_t idx = ItemAt(event.mouse_data.x, event.mouse_data.y);
        const int32_t btn = ButtonAt(event.mouse_data.x, event.mouse_data.y);
        bool changed = btn != hover_button_;
        hover_button_ = btn;
        if (idx >= 0 && (uint32_t)idx != highlighted_index_) {
            highlighted_index_ = (uint32_t)idx;
            changed = true;
        }
        if (changed) {
            InvalidateContent();
            kos::ui::InvalidateWindow(GetWindowId());
        }
        return idx >= 0 || btn >= 0;
    }
    // One click opens the entry, on release: closing the menu on the press
    // would let the rest of the click land on the window below it.
    if (event.type == input::EventType::MousePress && (event.mouse_data.changed_button == 1u)) {
        const int32_t idx = ItemAt(event.mouse_data.x, event.mouse_data.y);
        pressed_index_ = idx;
        pressed_button_ = ButtonAt(event.mouse_data.x, event.mouse_data.y);
        if (idx < 0 && pressed_button_ < 0) return false;
        if (idx >= 0) highlighted_index_ = (uint32_t)idx;
        InvalidateContent();
        return true;
    }
    if (event.type == input::EventType::MouseRelease && event.mouse_data.changed_button == 1u) {
        const int32_t idx = ItemAt(event.mouse_data.x, event.mouse_data.y);
        const int32_t btn = ButtonAt(event.mouse_data.x, event.mouse_data.y);
        const bool open = (idx >= 0 && idx == pressed_index_);
        const bool button = (btn >= 0 && btn == pressed_button_);
        const bool had = pressed_button_ >= 0;
        pressed_index_ = pressed_button_ = -1;
        if (button) session_action_ = (SessionAction)(btn + 1);
        else if (open) selection_pending_ = true;
        else {
            if (had) InvalidateContent();
            return false;
        }
        InvalidateContent();
        return true;
    }
    if (event.type == input::EventType::KeyPress) {
        // Keys arrive as characters / KOs key codes (0xF3 up, 0xF4 down, ...)
        const uint32_t key = event.key_data.key_code & 0xFFu;
        if (key == 0xF3u) {                                  // Up
            highlighted_index_ = highlighted_index_ > 0 ? highlighted_index_ - 1 : (shown_count_ ? shown_count_ - 1 : 0);
        } else if (key == 0xF4u) {                           // Down
            highlighted_index_ = (highlighted_index_ + 1 < shown_count_) ? highlighted_index_ + 1 : 0;
        } else if (key == 0xF7u || key == 0xF1u) {           // Home, PgUp
            highlighted_index_ = 0;
        } else if (key == 0xF8u || key == 0xF2u) {           // End, PgDn
            highlighted_index_ = shown_count_ ? shown_count_ - 1 : 0;
        } else if (key == '\n' || key == '\r') {
            if (shown_count_) selection_pending_ = true;
        } else if (key == 27u) {                             // Esc: the search first, then the menu
            if (query_len_) { query_len_ = 0; query_[0] = 0; Filter(); }
            else close_pending_ = true;
        } else if (key == 8u || key == 127u) {               // Backspace
            if (!query_len_) return true;
            query_[--query_len_] = 0;
            Filter();
        } else if (key >= 32u && key < 127u) {               // typed: search
            if (query_len_ + 1u >= kQueryMax || (key == ' ' && !query_len_)) return true;
            query_[query_len_++] = (char)key;
            query_[query_len_] = 0;
            Filter();
        } else {
            return false;
        }
        InvalidateContent();
        return true;
    }
    return false;
}

}}  // namespace kos::ui
