// Training the CPU model inside KOs (#476). No kernel calls: the host tests
// (telemetry_tests) build this file as it is. kernel/docs/cpu_learn.md.
#include <process/cpu_learn.hpp>

#ifdef KOS_TELEMETRY_HOST
#include <cmath>
#endif

namespace kos { namespace process { namespace learn {

using experience::Entry;
using experience::kNone;
using cpumodel::kInputs;
using cpumodel::kHidden;
using cpumodel::kOutputs;

namespace {

constexpr double kLn2Hi = 6.93147180369123816490e-01;   // ln 2 in two parts (Cody and Waite,
constexpr double kLn2Lo = 1.90821492927058770002e-10;   // fdlibm's): k * kLn2Hi is exact
constexpr double kLog2e = 1.4426950408889634;
constexpr uint32_t kLevels = 101;           // quotas 0..100%

// 2^k as a double, for -1022 <= k <= 0
double pow2(int32_t k) {
    union { double d; uint64_t u; } v;
    v.u = (uint64_t)(uint32_t)(k + 1023) << 52;
    return v.d;
}

int32_t action_index(int32_t delta_pp) {
    for (uint32_t o = 0; o < kOutputs; ++o) if (cpumodel::kDeltaPp[o] == delta_pp) return (int32_t)o;
    return -1;
}

// Pool adjacent violators: the closest sequence that never goes down, with
// these weights. In place, n <= kLevels.
void isotonic(double* v, const double* w, uint32_t n) {
    double bv[kLevels], bw[kLevels];
    uint32_t bn[kLevels], k = 0;
    for (uint32_t i = 0; i < n; ++i) {
        bv[k] = v[i]; bw[k] = w[i]; bn[k] = 1; ++k;
        while (k > 1 && bv[k - 2] > bv[k - 1]) {
            const double v2 = bv[k - 1], w2 = bw[k - 1];
            const uint32_t n2 = bn[k - 1];
            --k;
            bv[k - 1] = (bv[k - 1] * bw[k - 1] + v2 * w2) / (bw[k - 1] + w2);
            bw[k - 1] += w2;
            bn[k - 1] += n2;
        }
    }
    uint32_t at = 0;
    for (uint32_t b = 0; b < k; ++b)
        for (uint32_t j = 0; j < bn[b]; ++j) v[at++] = bv[b];
}

int32_t quota_pct(int32_t permille) { return (permille + 5) / 10; }

// The curves of one load (#475's Signal), and its target quota; -1: none
int32_t target(const Entry* e, uint32_t n) {
    double units_sum[kLevels] = {}, frame_sum[kLevels] = {};
    uint32_t units_n[kLevels] = {}, frame_n[kLevels] = {};
    bool draws = false;
    for (uint32_t i = 0; i < n; ++i) {
        if (e[i].frame_us != kNone) draws = true;
        const Entry& x = e[i];
        if (x.windows != experience::kHorizon || (x.flags & experience::kPartial) || x.quota_permille < 0 ||
            x.quota_end_permille != x.quota_permille || x.quota_permille > 1000)
            continue;
        const int32_t q = quota_pct(x.quota_end_permille);
        units_sum[q] += (double)x.background_units_sum / (double)x.windows;
        ++units_n[q];
        if (x.mean_frame_us != kNone) { frame_sum[q] += (double)x.mean_frame_us / 1000.0; ++frame_n[q]; }
    }
    if (!units_n[100]) return -1;
    double units[kLevels], w[kLevels];
    uint32_t level[kLevels], k = 0;
    for (uint32_t q = 0; q < kLevels; ++q)
        if (units_n[q]) { level[k] = q; units[k] = units_sum[q] / units_n[q]; w[k] = units_n[q]; ++k; }
    isotonic(units, w, k);
    const double top = units[k - 1];       // the level of 100%, the highest
    if (!draws || top == 0) return 100;
    double frame[kLevels], fw[kLevels];
    uint32_t seen[kLevels], s = 0;
    for (uint32_t q = 0; q < kLevels; ++q)
        if (frame_n[q]) { seen[s] = q; frame[s] = frame_sum[q] / frame_n[q]; fw[s] = frame_n[q]; ++s; }
    if (!s) return 100;
    isotonic(frame, fw, s);
    // Allowed: background work at least kMinProgress of 100%, and a frame time seen
    bool any = false;
    double best = 0;
    uint32_t j = 0;
    bool allowed[kLevels] = {};
    for (uint32_t i = 0; i < k; ++i) {
        while (j < s && seen[j] < level[i]) ++j;
        if (units[i] >= kMinProgress * top && j < s && seen[j] == level[i]) {
            allowed[level[i]] = true;
            if (!any || frame[j] < best) best = frame[j];
            any = true;
        }
    }
    if (!any) return 100;
    int32_t t = -1;
    for (uint32_t i = 0; i < s; ++i)
        if (allowed[seen[i]] && frame[i] <= kFrameSlack * best) t = (int32_t)seen[i];
    return t;
}

int8_t label_of(int32_t t, int32_t quota_permille) {
    if (t < 0 || quota_permille < 0) return kNoLabel;
    const int32_t gap = t - quota_pct(quota_permille);
    return gap >= 10 ? 10 : gap >= 5 ? 5 : gap <= -10 ? -10 : gap <= -5 ? -5 : 0;
}

void label_load(const Entry* e, uint32_t n, int8_t* labels) {
    const int32_t t = target(e, n);
    for (uint32_t i = 0; i < n; ++i) labels[i] = label_of(t, e[i].quota_permille);
}

}  // namespace

double ExpNeg(double x) {
    if (x > 0) x = 0;
    if (x < -708.0) return 0.0;
    const int32_t k = (int32_t)(x * kLog2e - 0.5);
    if (k < -1022) return 0.0;
    const double r = (x - (double)k * kLn2Hi) - (double)k * kLn2Lo;
    double s = 1.0;
    for (int32_t i = 13; i >= 1; --i) s = 1.0 + s * r / (double)i;
    return s * pow2(k);
}

double Sqrt(double x) {
#ifdef KOS_TELEMETRY_HOST
    return std::sqrt(x);
#else
    double r;
    __asm__("fsqrt" : "=t"(r) : "0"(x));
    return r;
#endif
}

// ---- The signal --------------------------------------------------------------------

uint32_t Loads(const Entry* e, uint32_t n, uint16_t* load_of) {
    if (!n) return 0;
    uint32_t load = 0, gs = 0, start = 0, anchor_ready = 0;  // anchor_ready: kBlock times the mean
    bool anchored = false, anchor_draws = false;
    for (uint32_t i = 0; i < n; ++i) {
        if (i > gs && (e[i].boot != e[i - 1].boot || e[i].number != e[i - 1].number + 1 || e[i].cpus != e[i - 1].cpus)) {
            ++load; gs = i; start = 0; anchored = false;
        }
        load_of[i] = (uint16_t)load;
        if ((i - gs + 1 - start) % kBlock) continue;
        uint32_t ready = 0;
        bool draws = false, reduced = false;
        for (uint32_t j = i + 1 - kBlock; j <= i; ++j) {
            ready += e[j].ready_tasks;
            if (e[j].frame_us != kNone) draws = true;
            if (e[j].quota_permille >= 0 && e[j].quota_permille < 1000) reduced = true;
        }
        if (!anchored) { anchored = true; anchor_ready = ready; anchor_draws = draws; continue; }
        const uint32_t margin = (kReadyChange + (reduced ? e[i].cpus : 0)) * kBlock;
        const uint32_t diff = ready > anchor_ready ? ready - anchor_ready : anchor_ready - ready;
        if (diff > margin || draws != anchor_draws) {
            const uint32_t ns = i + 1 - kBlock;      // this block starts the next load
            if (ns > gs) ++load;
            for (uint32_t j = ns; j <= i; ++j) load_of[j] = (uint16_t)load;
            gs = ns; start = kBlock; anchored = false;
        }
    }
    return load + 1;
}

uint32_t Label(const Entry* e, uint32_t n, int8_t* labels, uint16_t* load_of) {
    const uint32_t loads = Loads(e, n, load_of);
    for (uint32_t a = 0; a < n;) {
        uint32_t b = a + 1;
        while (b < n && load_of[b] == load_of[a]) ++b;
        label_load(e + a, b - a, labels + a);
        a = b;
    }
    return loads;
}

cpumodel::Status Features(const Entry& e, float out[kInputs]) {
    telemetry::Sample s;
    s.complete = 1;
    s.cpus = e.cpus;
    s.cpu_permille = e.cpu_permille == experience::kNone16 ? telemetry::kNone : e.cpu_permille;
    s.ready_tasks = e.ready_tasks;
    s.frame_us = e.frame_us;
    s.ram_free_kib = e.ram_free_kib;
    s.ram_total_kib = e.ram_total_kib;
    s.background_permille = e.background_permille == experience::kNone16 ? telemetry::kNone : e.background_permille;
    s.quota_permille = e.quota_permille;
    return cpumodel::Features(s, out);
}

// ---- Rows --------------------------------------------------------------------------

const char* Name(Status s) {
    switch (s) {
        case Status::Idle: return "idle";
        case Status::Reading: return "reading";
        case Status::Training: return "training";
        case Status::Done: return "done";
        case Status::NoData: return "no-data";
        case Status::BadData: return "bad-data";
        case Status::NotFinite: return "not-finite";
        case Status::NoStore: return "no-store";
    }
    return "?";
}

Status Build(const Entry* e, uint32_t n, uint32_t bad, Row* rows, Dataset& d) {
    static int8_t labels[kWindow];
    static uint16_t load_of[kWindow];
    d = Dataset{};
    if (n > kWindow) n = kWindow;
    d.records = n;
    d.bad = bad;
    if (bad * 100 > (n + bad) * kMaxBadPercent) return Status::BadData;
    d.loads = Label(e, n, labels, load_of);
    static uint32_t per_load[kWindow];
    for (uint32_t i = 0; i < d.loads; ++i) per_load[i] = 0;
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (labels[i] == kNoLabel) continue;
        ++d.labelled;
        Row& r = rows[k];
        if (Features(e[i], r.f) != cpumodel::Status::Ok) continue;
        bool finite = true;
        for (uint32_t j = 0; j < kInputs; ++j) finite = finite && cpumodel::Finite(r.f[j]);
        if (!finite) continue;
        r.label = (uint8_t)action_index(labels[i]);
        r.weight = load_of[i];                 // for now: which load
        ++per_load[load_of[i]];
        ++d.by_label[r.label];
        ++k;
    }
    d.rows = k;
    for (uint32_t o = 0; o < kOutputs; ++o) if (d.by_label[o]) ++d.classes;
    if (k < kMinRows || d.classes < kMinClasses) return Status::NoData;
    // Every load weighs the same; then every label over all, as #81's dataset()
    double share[kOutputs] = {};
    for (uint32_t i = 0; i < k; ++i) {
        const uint32_t load = (uint32_t)rows[i].weight;
        rows[i].weight = 1.0 / (double)per_load[load];
        share[rows[i].label] += rows[i].weight;
    }
    for (uint32_t i = 0; i < k; ++i) rows[i].weight = rows[i].weight / Sqrt(share[rows[i].label]);
    return Status::Idle;
}

// ---- Reading -----------------------------------------------------------------------

int32_t ReadNewest(experience::Files& f, Entry* out, uint32_t max, uint32_t& bad) {
    using experience::kRecordBytes;
    using experience::kSegments;
    bad = 0;
    uint32_t last[kSegments] = {}, records[kSegments] = {};
    bool any = false;
    uint32_t newest = 0;
    // The newest number in each segment, from its end
    for (uint32_t s = 0; s < kSegments; ++s) {
        char path[32];
        experience::SegmentPath(s, path);
        const int32_t size = f.Size(path);
        if (size <= 0) continue;
        any = true;
        records[s] = (uint32_t)size / kRecordBytes;
        for (uint32_t back = 0; back < records[s] && back < 4; ++back) {
            uint8_t buf[kRecordBytes];
            Entry e;
            if (f.ReadAt(path, (records[s] - 1 - back) * kRecordBytes, buf, kRecordBytes) != (int32_t)kRecordBytes) break;
            if (experience::Decode(buf, e)) { last[s] = e.number; break; }
        }
        if (last[s] > newest) newest = last[s];
    }
    if (!any) return -1;
    // Oldest segment first; only those that may hold one of the newest `max`
    uint32_t order[kSegments], k = 0;
    for (uint32_t s = 0; s < kSegments; ++s)
        if (last[s] && last[s] + max > newest) order[k++] = s;
    for (uint32_t a = 1; a < k; ++a)
        for (uint32_t b = a; b > 0 && last[order[b - 1]] > last[order[b]]; --b) {
            const uint32_t t = order[b]; order[b] = order[b - 1]; order[b - 1] = t;
        }
    // A ring of the newest `max`, in order of number
    uint32_t n = 0, head = 0, prev = 0;
    static uint8_t chunk[kRecordBytes * 64];
    for (uint32_t a = 0; a < k; ++a) {
        const uint32_t s = order[a];
        char path[32];
        experience::SegmentPath(s, path);
        // Skip what is too old to matter: at most `max` records from the end
        const uint32_t first = records[s] > max + 4 ? records[s] - max - 4 : 0;
        for (uint32_t at = first; at < records[s];) {
            const uint32_t want = records[s] - at < 64 ? records[s] - at : 64;
            const int32_t got = f.ReadAt(path, at * kRecordBytes, chunk, want * kRecordBytes);
            if (got <= 0) break;
            const uint32_t whole = (uint32_t)got / kRecordBytes;
            for (uint32_t i = 0; i < whole; ++i) {
                Entry e;
                if (!experience::Decode(chunk + i * kRecordBytes, e)) { ++bad; continue; }
                if (e.number <= prev || e.number + max <= newest) continue;   // not newer, or too old
                prev = e.number;
                out[(head + n) % max] = e;
                if (n < max) ++n; else head = (head + 1) % max;
            }
            if (whole < want) break;
            at += whole;
        }
    }
    // Rotate so that out[0] is the oldest: three reversals, in place
    auto reverse = [out](uint32_t a, uint32_t b) {
        while (a + 1 < b) { --b; const Entry t = out[a]; out[a] = out[b]; out[b] = t; ++a; }
    };
    if (head) { reverse(0, head); reverse(head, n); reverse(0, n); }
    return (int32_t)n;
}

// ---- Training ----------------------------------------------------------------------

uint32_t Trainer::Random() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return rng_;
}

void Trainer::Shuffle() {
    for (uint32_t i = n_; i > 1; --i) {
        const uint32_t j = Random() % i;
        const uint16_t t = order_[i - 1]; order_[i - 1] = order_[j]; order_[j] = t;
    }
}

void Trainer::Start(const Row* rows, uint32_t n, uint32_t seed) {
    rows_ = rows;
    n_ = n > kWindow ? kWindow : n;
    at_ = epoch_ = t_ = 0;
    done_ = failed_ = false;
    rng_ = seed ? seed : 1;
    b1t_ = b2t_ = 1.0;
    // Uniform: He for the ReLU layer, sqrt(3 / fan-in) for the outputs
    const double a1 = Sqrt(6.0 / kInputs), a2 = Sqrt(3.0 / kHidden);
    for (uint32_t k = 0; k < kParams; ++k) {
        double a = 0, fixed = 0;
        bool random = true;
        if (k < kB1) a = a1;
        else if (k < kW2) { random = false; fixed = 0.1; }
        else if (k < kB2) a = a2;
        else random = false;
        if (random) {
            const double u = (double)(Random() >> 8) / 16777216.0;
            p_[k] = (2.0 * u - 1.0) * a;
        } else {
            p_[k] = fixed;
        }
        m_[k] = v_[k] = 0;
    }
    for (uint32_t i = 0; i < n_; ++i) order_[i] = (uint16_t)i;
    if (!n_) { failed_ = true; return; }
    Shuffle();
}

bool Trainer::Step() {
    if (done_ || failed_) return false;
    const uint32_t end = at_ + kBatch < n_ ? at_ + kBatch : n_;
    double g[kParams];
    for (uint32_t k = 0; k < kParams; ++k) g[k] = 0;
    double total = 0;
    for (uint32_t b = at_; b < end; ++b) total += rows_[order_[b]].weight;
    for (uint32_t b = at_; b < end; ++b) {
        const Row& r = rows_[order_[b]];
        double x[kInputs], h[kHidden], z[kOutputs];
        for (uint32_t i = 0; i < kInputs; ++i) x[i] = ((double)r.f[i] - (double)kMean[i]) / (double)kScale[i];
        for (uint32_t j = 0; j < kHidden; ++j) {
            double a = p_[kB1 + j];
            for (uint32_t i = 0; i < kInputs; ++i) a += p_[j * kInputs + i] * x[i];
            h[j] = a > 0 ? a : 0.0;
        }
        double top = 0;
        for (uint32_t o = 0; o < kOutputs; ++o) {
            double a = p_[kB2 + o];
            for (uint32_t j = 0; j < kHidden; ++j) a += p_[kW2 + o * kHidden + j] * h[j];
            z[o] = a;
            if (o == 0 || a > top) top = a;
        }
        double e[kOutputs], s = 0;
        for (uint32_t o = 0; o < kOutputs; ++o) { e[o] = ExpNeg(z[o] - top); s += e[o]; }
        double d[kOutputs];
        for (uint32_t o = 0; o < kOutputs; ++o)
            d[o] = (e[o] / s - (o == r.label ? 1.0 : 0.0)) * r.weight / total;
        for (uint32_t o = 0; o < kOutputs; ++o) {
            g[kB2 + o] += d[o];
            for (uint32_t j = 0; j < kHidden; ++j) g[kW2 + o * kHidden + j] += d[o] * h[j];
        }
        for (uint32_t j = 0; j < kHidden; ++j) {
            if (h[j] <= 0) continue;
            double back = 0;
            for (uint32_t o = 0; o < kOutputs; ++o) back += d[o] * p_[kW2 + o * kHidden + j];
            g[kB1 + j] += back;
            for (uint32_t i = 0; i < kInputs; ++i) g[j * kInputs + i] += back * x[i];
        }
    }
    ++t_;
    b1t_ *= kBeta1;
    b2t_ *= kBeta2;
    const double c1 = 1.0 - b1t_, c2 = 1.0 - b2t_;
    const double lr = kRate * (1.0 - (double)epoch_ / (double)kEpochs);
    for (uint32_t k = 0; k < kParams; ++k) {
        m_[k] = kBeta1 * m_[k] + (1.0 - kBeta1) * g[k];
        v_[k] = kBeta2 * v_[k] + (1.0 - kBeta2) * g[k] * g[k];
        p_[k] -= lr * (m_[k] / c1 / (Sqrt(v_[k] / c2) + kEpsilon) + kDecay * p_[k]);
        // NaN and infinities: v - v is not 0 for them
        if (!(p_[k] - p_[k] == 0.0)) { failed_ = true; return false; }
    }
    at_ = end;
    if (at_ >= n_) {
        at_ = 0;
        if (++epoch_ >= kEpochs) { done_ = true; return false; }
        Shuffle();
    }
    return true;
}

bool Trainer::Weights(cpumodel::Model& out, uint32_t model_version) const {
    if (!done_) return false;
    cpumodel::Model m;
    for (uint32_t j = 0; j < kHidden; ++j) {
        for (uint32_t i = 0; i < kInputs; ++i) m.w1[j][i] = (float)p_[j * kInputs + i];
        m.b1[j] = (float)p_[kB1 + j];
    }
    for (uint32_t o = 0; o < kOutputs; ++o) {
        for (uint32_t j = 0; j < kHidden; ++j) m.w2[o][j] = (float)p_[kW2 + o * kHidden + j];
        m.b2[o] = (float)p_[kB2 + o];
    }
    for (uint32_t k = 0; k < kParams; ++k) if (!cpumodel::Finite((float)p_[k])) return false;
    m.info.format_version = cpumodel::kFormatVersion;
    m.info.feature_version = cpumodel::kFeatureVersion;
    m.info.model_version = model_version;
    m.info.trained = 1;
    for (uint32_t i = 0; i < kInputs; ++i) { m.info.norm.mean[i] = kMean[i]; m.info.norm.scale[i] = kScale[i]; }
    m.valid = true;
    out = m;
    return true;
}

double Accuracy(const cpumodel::Model& m, const Row* rows, uint32_t n) {
    if (!n) return 0;
    uint32_t right = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const cpumodel::Decision d = cpumodel::Infer(m, rows[i].f);
        if (d.proposed && (uint32_t)d.action == rows[i].label) ++right;
    }
    return (double)right / (double)n;
}

}}}  // namespace kos::process::learn
