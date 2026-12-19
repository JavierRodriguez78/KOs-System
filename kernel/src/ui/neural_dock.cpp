// The neural network widget: see neural_dock.hpp
#include <ui/neural_dock.hpp>
#include <ui/framework.hpp>
#include <ui/theme.hpp>
#include <graphics/compositor.hpp>
#include <graphics/font8x8_basic.hpp>
#include <lib/stdio.hpp>
#include <memory/heap.hpp>
#include <process/cpu_telemetry.hpp>

namespace kos { namespace ui {

namespace {

using namespace kos::common;
namespace cm = kos::process::cpumodel;
namespace ad = kos::process::adaptive;

constexpr uint32_t kCount[3] = { cm::kInputs, cm::kHidden, cm::kOutputs };
constexpr const char* kInputName[cm::kInputs] = { "CPU", "RDY", "FRM", "RAM", "BG", "QTA" };
constexpr const char* kOutputName[cm::kOutputs] = { "-10", "-5", "0", "+5", "+10" };
constexpr uint32_t kPositive = theme::kAccentHover, kNegative = 0xFFF59E0Bu;
constexpr int32_t kHeader = 16, kWeak = 24;        // connections below kWeak carry no pulse

uint32_t blend(uint32_t a, uint32_t b, uint32_t t) {   // t: 0 (a) to 255 (b)
    uint32_t out = 0xFF000000u;
    for (uint32_t shift = 0; shift < 24; shift += 8) {
        const uint32_t x = (a >> shift) & 0xFFu, y = (b >> shift) & 0xFFu;
        out |= ((x * (255u - t) + y * t) / 255u) << shift;
    }
    return out;
}

uint32_t magnitude(int32_t v) { return (uint32_t)(v < 0 ? -v : v); }

}  // namespace

NeuralDockComponent::Mode NeuralDockComponent::ModeOf(const ad::View& v, uint64_t now_us) {
    if (!v.running) return Mode::Stopped;
    if (v.model != cm::Status::Ok) return Mode::NoModel;
    const bool recent = v.serial != 0 && now_us >= v.at_us && now_us - v.at_us < kRecentMs * 1000u;
    return recent ? Mode::Working : Mode::Waiting;
}

bool NeuralDockComponent::WantsFrame(uint64_t now_us) {
    if (now_us < next_step_us_) return false;
    next_step_us_ = now_us + kStepMs * 1000u;
    ad::GetView(view_);
    mode_ = ModeOf(view_, now_us);
    if (mode_ != drawn_mode_ || view_.serial != drawn_serial_) stale_ = true;
    // One step past the end, to take the last pulses away
    const bool pulses = mode_ == Mode::Working && now_us - view_.at_us < (kPulseMs + kStepMs) * 1000u;
    return stale_ || pulses;
}

void NeuralDockComponent::Plot(int32_t x, int32_t y, uint32_t color) {
    if (x > 0 && y > 0 && x < (int32_t)w_ - 1 && y < (int32_t)h_ - 1) pixels_[(uint32_t)y * w_ + (uint32_t)x] = color;
}

void NeuralDockComponent::Line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color) {
    const int32_t dx = x1 - x0, dy = y1 < y0 ? y0 - y1 : y1 - y0, sy = y1 < y0 ? -1 : 1;   // x0 < x1 always
    int32_t err = dx - dy;
    for (;;) {
        Plot(x0, y0, color);
        if (x0 == x1 && y0 == y1) return;
        const int32_t twice = 2 * err;
        if (twice > -dy) { err -= dy; ++x0; }
        if (twice < dx) { err += dx; y0 += sy; }
    }
}

void NeuralDockComponent::Node(int32_t x, int32_t y, uint32_t fill, uint32_t ring) {
    for (int32_t j = -4; j <= 4; ++j) {
        for (int32_t i = -4; i <= 4; ++i) {
            const int32_t d = i * i + j * j;
            if (d <= 8) Plot(x + i, y + j, fill);
            else if (d <= 17) Plot(x + i, y + j, ring);
        }
    }
}

void NeuralDockComponent::Text(int32_t x, int32_t y, const char* text, uint32_t color) {
    for (; *text; ++text, x += 8) {
        const uint8_t* glyph = kos::gfx::kFont8x8Basic[*text >= 32 && *text < 127 ? *text - 32 : '?' - 32];
        for (int32_t j = 0; j < 8; ++j)
            for (int32_t i = 0; i < 8; ++i)
                if (glyph[j] & (1u << i)) Plot(x + i, y + j, color);
    }
}

void NeuralDockComponent::At(uint32_t layer, uint32_t index, int32_t& x, int32_t& y) const {
    const int32_t left = 42, right = (int32_t)w_ - 42;
    x = left + (right - left) * (int32_t)layer / 2;
    const int32_t top = kHeader + 2, room = (int32_t)h_ - top - 4, n = (int32_t)kCount[layer];
    y = top + (room * (2 * (int32_t)index + 1)) / (2 * n);
}

void NeuralDockComponent::Draw() {
    const bool live = mode_ == Mode::Working;       // else the network is drawn dark
    const cm::Activity& a = view_.activity;
    for (uint32_t y = 0; y < h_; ++y) {
        for (uint32_t x = 0; x < w_; ++x) {
            const bool top = y == 0 || x == 0, bottom = y == h_ - 1 || x == w_ - 1;
            pixels_[y * w_ + x] = top ? theme::kBorderStrong : bottom ? theme::kBorder : theme::kSurface;
        }
    }

    // Connections, the strong ones over the weak ones
    for (uint32_t pass = 0; pass < (live ? 2u : 1u); ++pass) {
        for (uint32_t layer = 0; layer < 2; ++layer) {
            for (uint32_t to = 0; to < kCount[layer + 1]; ++to) {
                for (uint32_t from = 0; from < kCount[layer]; ++from) {
                    const int32_t v = !live ? 0 : layer ? a.hidden_out[to][from] : a.in_hidden[to][from];
                    if ((magnitude(v) >= (uint32_t)kWeak) != (pass == 1)) continue;
                    int32_t x0, y0, x1, y1;
                    At(layer, from, x0, y0);
                    At(layer + 1, to, x1, y1);
                    const uint32_t idle = blend(theme::kSurface, theme::kBorder, 150);
                    Line(x0, y0, x1, y1, pass ? blend(idle, v < 0 ? kNegative : kPositive, 40 + magnitude(v) * 3 / 2) : idle);
                }
            }
        }
    }

    for (uint32_t layer = 0; layer < 3; ++layer) {
        for (uint32_t i = 0; i < kCount[layer]; ++i) {
            int32_t x, y;
            At(layer, i, x, y);
            const uint32_t level = !live ? 0 : layer == 0 ? a.input[i] : layer == 1 ? a.hidden[i] : a.output[i];
            const bool chosen = live && layer == 2 && i == a.action;
            Node(x, y, blend(theme::kSurfaceRaised, chosen ? theme::kOk : kPositive, level),
                 chosen ? theme::kOk : live ? theme::kTextMuted : theme::kBorderStrong);
            if (layer == 1) continue;
            const char* name = layer ? kOutputName[i] : kInputName[i];
            Text(layer ? x + 9 : 7, y - 4, name, chosen ? theme::kOk : live ? theme::kTextSecondary : theme::kTextMuted);
        }
    }

    const char* state = "STOPPED";
    uint32_t color = theme::kTextMuted;
    if (mode_ == Mode::NoModel) { state = "NO MODEL"; color = theme::kWarn; }
    if (mode_ == Mode::Waiting) { state = "WAITING"; color = theme::kWarn; }
    if (mode_ == Mode::Working) { state = "WORKING"; color = theme::kOk; }
    Text(7, 5, "NEURAL NET", theme::kAccentHover);
    for (int32_t j = 0; j < 6; ++j) for (int32_t i = 0; i < 6; ++i) Plot(101 + i, 6 + j, color);
    Text(111, 5, state, color);
    // Test weights are not a trained model: say so
    if ((mode_ == Mode::Working || mode_ == Mode::Waiting) && !view_.trained)
        Text((int32_t)w_ - 7 - 4 * 8, 5, "TEST", theme::kWarn);
}

void NeuralDockComponent::Render() {
    kos::gfx::WindowDesc d;
    if (!GetWindowId() || !GetWindowDesc(GetWindowId(), d) || d.w <= 102 || d.h <= 62) return;
    if (d.w - 2 != w_ || d.h - 2 != h_ || !pixels_) {
        if (pixels_) kos::memory::Heap::Free(pixels_);
        w_ = d.w - 2;
        h_ = d.h - 2;
        pixels_ = (uint32_t*)kos::memory::Heap::Alloc(w_ * h_ * 4u, 16);
        stale_ = true;
        if (!pixels_) return;                       // the plain window stays
    }
    if (stale_) {
        Draw();
        drawn_serial_ = view_.serial;
        drawn_mode_ = mode_;
        stale_ = false;
    }
    using kos::gfx::Compositor;
    const uint32_t ox = d.x + 1, oy = d.y + 1;
    Compositor::DrawImage(ox, oy, w_, h_, pixels_, w_);

    // Pulses: first half from the inputs to the hidden layer, then on to the outputs
    const uint64_t now = kos::process::telemetry::NowUs();
    if (mode_ != Mode::Working || now < view_.at_us || now - view_.at_us >= kPulseMs * 1000u) return;
    const uint32_t ms = (uint32_t)(now - view_.at_us) / 1000u, half = kPulseMs / 2;
    const uint32_t layer = ms >= half ? 1 : 0;
    const int32_t part = (int32_t)(ms % half);
    for (uint32_t to = 0; to < kCount[layer + 1]; ++to) {
        for (uint32_t from = 0; from < kCount[layer]; ++from) {
            const int32_t v = layer ? view_.activity.hidden_out[to][from] : view_.activity.in_hidden[to][from];
            if (magnitude(v) < (uint32_t)kWeak) continue;
            int32_t x0, y0, x1, y1;
            At(layer, from, x0, y0);
            At(layer + 1, to, x1, y1);
            const int32_t x = x0 + (x1 - x0) * part / (int32_t)half, y = y0 + (y1 - y0) * part / (int32_t)half;
            Compositor::FillRect(ox + (uint32_t)x - 1, oy + (uint32_t)y - 1, 3, 3,
                                 v < 0 ? 0xFFFDE68Au : 0xFFFFFFFFu);
        }
    }
}

}}  // namespace kos::ui
