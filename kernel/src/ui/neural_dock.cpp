// The neural network widget: see neural_dock.hpp
#include <ui/neural_dock.hpp>
#include <ui/framework.hpp>
#include <ui/theme.hpp>
#include <graphics/compositor.hpp>
#include <graphics/font8x8_basic.hpp>
#include <lib/stdio.hpp>
#include <memory/heap.hpp>
#include <process/cpu_telemetry.hpp>
#include <process/cpu_experience_service.hpp>
#include <process/cpu_learn_service.hpp>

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

// A proposal as text: -10, -5, 0, +5, +10, or - for none
const char* pp_text(int32_t pp, char out[8]) {
    if (pp == -128) return "-";
    kos::sys::snprintf(out, 8, "%s%d", pp > 0 ? "+" : "", pp);
    return out;
}

// Thousandths of a step as 0.41
const char* err_text(uint32_t milli, char out[12]) {
    const uint32_t hundredths = (milli + 5) / 10;
    kos::sys::snprintf(out, 12, "%u.%u%u", hundredths / 100, hundredths / 10 % 10, hundredths % 10);
    return out;
}

// Seconds rounded to what is shown: seconds, then minutes, then hours
uint32_t shown_ago(uint32_t s) { return s < 100 ? s : s < 6000 ? s / 60 * 60 : s / 3600 * 3600; }

const char* ago_text(uint32_t s, char out[12]) {
    if (s < 100) kos::sys::snprintf(out, 12, "%uS", s);
    else if (s < 6000) kos::sys::snprintf(out, 12, "%uM", s / 60);
    else kos::sys::snprintf(out, 12, "%uH", s / 3600);
    return out;
}

}  // namespace

bool NeuralDockComponent::Learning::operator!=(const Learning& o) const {
    static_assert(sizeof(Learning) % 4 == 0, "plain 32-bit fields");
    const uint32_t* a = reinterpret_cast<const uint32_t*>(this);
    const uint32_t* b = reinterpret_cast<const uint32_t*>(&o);
    for (uint32_t i = 0; i < sizeof(Learning) / 4; ++i) if (a[i] != b[i]) return true;
    return false;
}

NeuralDockComponent::Learning NeuralDockComponent::LearningOf(const ad::View& v, uint64_t now_us) {
    namespace ex = kos::process::experience;
    namespace ln = kos::process::learn;
    Learning l;
    const ad::State a = ad::Get();
    l.charge = !v.running ? 0 : a.charge == ad::Charge::Nobody ? 1 : a.charge == ad::Charge::Model ? 4 : a.explore ? 2 : 3;
    const ex::State e = ex::Get();
    constexpr uint32_t kRoom = ex::kSegments * ex::kSegmentRecords;
    l.store_ok = e.status == ex::Status::Ok;
    l.kept = e.total < kRoom ? e.total : kRoom;
    l.space_pct = l.kept ? (l.kept * 100u + kRoom - 1) / kRoom : 0;      // a record or more: at least 1%
    const ln::State s = ln::Get();
    l.train = (uint32_t)s.status;
    l.train_pct = s.total_batches ? s.batches * 100u / s.total_batches : 0;
    l.runs = s.runs;
    // The weights the service has: learned ones only while it runs them
    l.weights = a.source != ad::ModelSource::Learned ? 0 : s.weights.source == kos::process::weights::Source::Previous ? 2 : 1;
    l.version = l.weights ? s.weights.model_version : 0;
    l.verdict = (uint32_t)s.verdict;
    l.wins = s.wins;
    l.need = s.need;
    l.scored = s.score.scored;
    l.rule_err = s.score.rule_err_milli;
    l.model_err = s.score.model_err_milli;
    l.rule_pp = v.running ? v.rule_pp : -128;
    l.model_pp = v.running ? v.model_pp : -128;
    l.changed_by = (uint32_t)v.changed_by;
    l.changed_pp = v.changed_pp;
    l.changed_ago = v.changed_by == ad::View::By::Nobody || now_us < v.changed_at_us ? 0
                  : shown_ago((uint32_t)((now_us - v.changed_at_us) / 1000000u));
    return l;
}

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
    learning_ = LearningOf(view_, now_us);
    if (mode_ != drawn_mode_ || view_.serial != drawn_serial_ || learning_ != drawn_learning_) stale_ = true;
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

// The network on the left, the learning on the right
int32_t NeuralDockComponent::NetWidth() const { return (int32_t)w_ * 48 / 100; }

void NeuralDockComponent::At(uint32_t layer, uint32_t index, int32_t& x, int32_t& y) const {
    const int32_t left = 38, right = NetWidth() - 34;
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

    // The dot: whether the model infers; the words: who has the quota
    uint32_t dot = theme::kTextMuted;
    if (mode_ == Mode::NoModel || mode_ == Mode::Waiting) dot = theme::kWarn;
    if (mode_ == Mode::Working) dot = theme::kOk;
    static const char* const kCharge[5] = { "STOPPED", "OBSERVING", "LEARNING", "RULE ONLY", "MODEL IN CHARGE" };
    static const uint32_t kChargeColor[5] = { theme::kTextMuted, theme::kTextSecondary, theme::kAccentHover,
                                              theme::kTextSecondary, theme::kOk };
    Text(7, 5, "NEURAL NET", theme::kAccentHover);
    for (int32_t j = 0; j < 6; ++j) for (int32_t i = 0; i < 6; ++i) Plot(101 + i, 6 + j, dot);
    Text(111, 5, kCharge[learning_.charge], kChargeColor[learning_.charge]);
    const int32_t split = NetWidth() + 2;
    for (int32_t y = kHeader + 2; y < (int32_t)h_ - 4; ++y) Plot(split, y, theme::kBorder);
    Panel(split + 4);
}

// Seven lines; with nothing yet, each says so rather than showing zeros
void NeuralDockComponent::Panel(int32_t x) {
    namespace ln = kos::process::learn;
    namespace sh = kos::process::shadow;
    const Learning& l = learning_;
    char t[32], a[12], b[12];
    int32_t y = kHeader + 2;
    auto line = [&](const char* text, uint32_t color) { Text(x, y, text, color); y += 12; };
    const uint32_t muted = theme::kTextMuted, plain = theme::kTextSecondary;

    if (l.kept) { kos::sys::snprintf(t, sizeof t, "EXP %u %u%%", l.kept, l.space_pct); line(t, plain); }
    else line(l.store_ok ? "EXP: NONE YET" : "EXP: NO STORE", l.store_ok ? muted : theme::kWarn);

    const ln::Status ts = (ln::Status)l.train;
    if (ts == ln::Status::Training || ts == ln::Status::Reading) {
        kos::sys::snprintf(t, sizeof t, "TRAINING %u%%", l.train_pct);
        line(t, theme::kAccentHover);
    } else if (ts == ln::Status::NoData) line("TRAIN: NO DATA", theme::kWarn);
    else if (ts == ln::Status::NotFinite || ts == ln::Status::BadData || ts == ln::Status::NoStore) line("TRAIN: FAILED", theme::kWarn);
    else if (l.runs) { kos::sys::snprintf(t, sizeof t, "TRAINED %uX", l.runs); line(t, plain); }
    else line(l.weights ? "TRAIN: IDLE" : "TRAIN: NOT YET", muted);

    if (!l.weights) line("WEIGHTS: TEST", theme::kWarn);
    else {
        kos::sys::snprintf(t, sizeof t, l.weights == 2 ? "WEIGHTS V%u PREV" : "WEIGHTS V%u", l.version);
        line(t, theme::kOk);
    }

    const sh::Verdict v = (sh::Verdict)l.verdict;
    if (!l.weights) line("SHADOW: NO MODEL", muted);
    else if (v == sh::Verdict::None) line("SHADOW: NONE YET", muted);
    else if (v == sh::Verdict::Waiting && !l.scored) line("SHADOW: WAITING", muted);
    else {
        const char* word = v == sh::Verdict::Win ? "WIN" : v == sh::Verdict::Tie ? "TIE" : v == sh::Verdict::Loss ? "LOSS" : "WAIT";
        kos::sys::snprintf(t, sizeof t, "SHADOW %s %u/%u", word, l.wins, l.need);
        line(t, v == sh::Verdict::Win ? theme::kOk : v == sh::Verdict::Loss ? theme::kWarn : plain);
    }
    if (l.weights && l.scored) {
        kos::sys::snprintf(t, sizeof t, "ERR M%s R%s", err_text(l.model_err, a), err_text(l.rule_err, b));
        line(t, plain);
    } else line("ERR: NONE YET", muted);

    // The proposals; the one whose holder has the quota in green
    const bool rule_on = l.charge == 2 || l.charge == 3, model_on = l.charge == 4;
    kos::sys::snprintf(t, sizeof t, "RULE %s", pp_text(l.rule_pp, a));
    Text(x, y, t, rule_on ? theme::kOk : plain);
    kos::sys::snprintf(t, sizeof t, "MODEL %s", pp_text(l.model_pp, b));
    Text(x + 9 * 8, y, t, model_on ? theme::kOk : plain);
    y += 12;

    if (l.changed_by == (uint32_t)ad::View::By::Nobody) line("NO CHANGE YET", muted);
    else {
        static const char* const kBy[4] = { "", "RULE", "MODEL", "TRY" };
        kos::sys::snprintf(t, sizeof t, "LAST %s %s %s", pp_text(l.changed_pp, a), kBy[l.changed_by & 3], ago_text(l.changed_ago, b));
        line(t, plain);
    }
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
        drawn_learning_ = learning_;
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
