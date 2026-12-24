// Host tests of the training inside KOs (#476):
//   cmake --build <build> --target telemetry_tests
// With --train DIR SEED it trains on the experiences in DIR and prints the
// result as JSON, for tools/cpu_learn.py compare.
#include <process/cpu_learn.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace kos::process;
using namespace kos::process::learn;
using experience::Entry;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct MemFiles final : experience::Files {
    std::map<std::string, std::vector<uint8_t>> files;
    int32_t Size(const char* p) override {
        auto it = files.find(p);
        return it == files.end() ? -1 : (int32_t)it->second.size();
    }
    int32_t ReadAt(const char* p, uint32_t off, uint8_t* buf, uint32_t len) override {
        auto it = files.find(p);
        if (it == files.end()) return -1;
        if (off >= it->second.size()) return 0;
        const uint32_t n = std::min<uint32_t>(len, (uint32_t)it->second.size() - off);
        std::memcpy(buf, it->second.data() + off, n);
        return (int32_t)n;
    }
    bool Write(const char*, const uint8_t*, uint32_t, bool) override { return false; }
    bool MakeDir(const char*) override { return true; }
    void Put(uint32_t seg, const std::vector<Entry>& v) {
        char path[32];
        experience::SegmentPath(seg, path);
        auto& f = files[path];
        for (const Entry& e : v) {
            uint8_t b[experience::kRecordBytes];
            experience::Encode(e, b);
            f.insert(f.end(), b, b + sizeof b);
        }
    }
};

// The files of a directory, as the store's paths
struct DirFiles final : experience::Files {
    std::string dir;
    std::string Map(const char* p) const {
        const char* name = std::strrchr(p, '/');
        return dir + (name ? name : p);
    }
    int32_t Size(const char* p) override {
        FILE* f = std::fopen(Map(p).c_str(), "rb");
        if (!f) return -1;
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fclose(f);
        return (int32_t)n;
    }
    int32_t ReadAt(const char* p, uint32_t off, uint8_t* buf, uint32_t len) override {
        FILE* f = std::fopen(Map(p).c_str(), "rb");
        if (!f) return -1;
        std::fseek(f, off, SEEK_SET);
        const size_t n = std::fread(buf, 1, len, f);
        std::fclose(f);
        return (int32_t)n;
    }
    bool Write(const char*, const uint8_t*, uint32_t, bool) override { return false; }
    bool MakeDir(const char*) override { return true; }
};

static Entry rec(uint32_t n, int32_t quota, uint32_t frame, uint32_t units, uint32_t ready = 4, uint32_t boot = 1) {
    Entry e;
    e.number = n; e.boot = boot; e.seq = n; e.cpus = 2; e.charge = experience::Charge::Rule;
    e.cpu_permille = 800; e.background_permille = 500; e.quota_permille = (int16_t)quota;
    e.ready_tasks = (uint16_t)ready; e.frame_us = frame; e.ram_free_kib = 60000; e.ram_total_kib = 131072;
    e.background_units = units; e.frames = frame == experience::kNone ? 0 : 20;
    e.windows = 5; e.frame_windows = frame == experience::kNone ? 0 : 5;
    e.mean_frame_us = frame; e.background_units_sum = units * 5; e.quota_end_permille = (int16_t)quota;
    return e;
}

static void exp_and_sqrt() {
    for (double x = 0; x >= -700; x -= 0.37) {
        const double a = ExpNeg(x), b = std::exp(x);
        CHECK(std::fabs(a - b) <= 4e-15 * b);
    }
    CHECK(ExpNeg(-800) == 0 && ExpNeg(1) == 1 && ExpNeg(0) == 1);
    CHECK(Sqrt(2.25) == 1.5 && Sqrt(0) == 0);
}

// The same cases as cpu_learning_signal.py's selftest
static void signal() {
    std::vector<Entry> r;
    for (uint32_t i = 0; i < 10; ++i) r.push_back(rec(i + 1, 1000, 100000, 800));
    for (uint32_t i = 0; i < 10; ++i) r.push_back(rec(i + 11, 500, 60000, 400));
    for (uint32_t i = 0; i < 10; ++i) r.push_back(rec(i + 21, 400, 58000, 300));
    kos::common::int8_t l[64];
    uint16_t load[64];
    CHECK(Label(r.data(), (uint32_t)r.size(), l, load) == 1);
    CHECK(l[0] == -10 && l[10] == 0 && l[20] == 10);
    // No program drawing: 100%
    std::vector<Entry> idle;
    for (uint32_t i = 0; i < 12; ++i) idle.push_back(rec(i + 1, i < 6 ? 1000 : 800, experience::kNone, 500));
    Label(idle.data(), 12, l, load);
    CHECK(l[11] == 10 && l[0] == 0);
    // Without 100%, no label
    std::vector<Entry> low;
    for (uint32_t i = 0; i < 8; ++i) low.push_back(rec(i + 1, 600, 50000, 300));
    Label(low.data(), 8, l, load);
    for (uint32_t i = 0; i < 8; ++i) CHECK(l[i] == kNoLabel);
    // New boot, gap: new loads
    std::vector<Entry> b(r.begin(), r.begin() + 5);
    b.push_back(rec(6, 1000, 100000, 800, 4, 2));
    CHECK(Loads(b.data(), 6, load) == 2);
    std::vector<Entry> g(r.begin(), r.begin() + 5);
    g.insert(g.end(), r.begin() + 6, r.begin() + 9);
    CHECK(Loads(g.data(), (uint32_t)g.size(), load) == 2);
    // Many more ready tasks: another load; the same, else
    std::vector<Entry> busy(r.begin(), r.begin() + 10);
    for (uint32_t i = 0; i < 10; ++i) busy.push_back(rec(i + 11, 1000, 100000, 800, 12));
    CHECK(Loads(busy.data(), 20, load) == 2 && load[9] == 0 && load[10] == 1);
    CHECK(Loads(r.data(), 20, load) == 1);
    // A change in the middle of a block splits once, at the block
    std::vector<Entry> s(r.begin(), r.begin() + 8);
    for (uint32_t i = 0; i < 17; ++i) s.push_back(rec(i + 9, 1000, 100000, 800, 12));
    CHECK(Loads(s.data(), 25, load) == 2 && load[4] == 0 && load[5] == 1 && load[24] == 1);
    // Features as the model's
    float f[cpumodel::kInputs];
    CHECK(Features(r[0], f) == cpumodel::Status::Ok && f[0] == 80.0f && f[1] == 2.0f && f[2] == 100.0f && f[5] == 100.0f);
    Entry bad = r[0];
    bad.cpu_permille = experience::kNone16;
    CHECK(Features(bad, f) == cpumodel::Status::IncompleteInput);
}

static std::vector<Entry> learnable(uint32_t loads, uint32_t per_load, uint32_t first = 1) {
    std::vector<Entry> v;
    uint32_t n = first;
    for (uint32_t l = 0; l < loads; ++l)
        for (uint32_t i = 0; i < per_load; ++i, ++n) {
            const int32_t q = 1000 - (int32_t)((i / 10) % 9) * 100;           // 100%, 90%... 20%, again
            v.push_back(rec(n, q, 30000 + (uint32_t)q * 100, (uint32_t)q, 2 + l % 3, l + 1));
        }
    return v;
}

static void dataset() {
    static Row rows[kWindow];
    Dataset d;
    auto v = learnable(4, 200);
    CHECK(Build(v.data(), (uint32_t)v.size(), 0, rows, d) == Status::Idle);
    CHECK(d.records == 800 && d.loads == 4 && d.rows == 800 && d.classes >= 2);
    double total = 0;
    for (uint32_t i = 0; i < d.rows; ++i) { CHECK(rows[i].weight > 0); total += rows[i].weight; }
    CHECK(total > 0);
    // Too few rows, one label, damaged
    CHECK(Build(v.data(), 100, 0, rows, d) == Status::NoData);
    std::vector<Entry> flat;
    for (uint32_t i = 0; i < 400; ++i) flat.push_back(rec(i + 1, 1000, experience::kNone, 500));
    CHECK(Build(flat.data(), 400, 0, rows, d) == Status::NoData && d.classes == 1);
    CHECK(Build(v.data(), 800, 100, rows, d) == Status::BadData);
    CHECK(Build(v.data(), 800, 80, rows, d) == Status::Idle);
}

static void reading() {
    static Entry out[kWindow];
    uint32_t bad = 0;
    MemFiles none;
    CHECK(ReadNewest(none, out, kWindow, bad) == -1);
    // Three segments, the store wrapped round: segment 0 holds the newest
    MemFiles f;
    std::vector<Entry> a, b, c;
    for (uint32_t i = 1; i <= 2048; ++i) a.push_back(rec(i, 1000, 40000, 500));
    for (uint32_t i = 2049; i <= 3000; ++i) b.push_back(rec(i, 1000, 40000, 500));
    for (uint32_t i = 3001; i <= 3100; ++i) c.push_back(rec(i, 1000, 40000, 500));
    f.Put(1, a); f.Put(2, b); f.Put(0, c);
    const int32_t n = ReadNewest(f, out, kWindow, bad);
    CHECK(n == (int32_t)kWindow && bad == 0);
    CHECK(out[0].number == 3100 - kWindow + 1 && out[kWindow - 1].number == 3100);
    bool ascending = true;
    for (int32_t i = 1; i < n; ++i) ascending = ascending && out[i].number == out[i - 1].number + 1;
    CHECK(ascending);
    // A damaged record is counted and left out
    char path[32];
    experience::SegmentPath(2, path);
    f.files[path][100 * experience::kRecordBytes + 9] ^= 0xFF;
    CHECK(ReadNewest(f, out, kWindow, bad) == (int32_t)kWindow - 1 && bad == 1);
    // Fewer than kWindow
    MemFiles s;
    s.Put(0, c);
    CHECK(ReadNewest(s, out, kWindow, bad) == 100 && out[0].number == 3001 && out[99].number == 3100);
}

static void training() {
    static Row rows[kWindow];
    Dataset d;
    auto v = learnable(6, 300);
    CHECK(Build(v.data(), (uint32_t)v.size(), 0, rows, d) == Status::Idle);
    static Trainer t, u;
    t.Start(rows, d.rows, 476);
    uint32_t steps = 0;
    while (t.Step()) ++steps;
    CHECK(t.Done() && !t.Failed() && t.Epoch() == kEpochs);
    CHECK(steps + 1 == t.TotalBatches() && t.Batches() == t.TotalBatches());
    cpumodel::Model m;
    CHECK(t.Weights(m, 7) && m.valid && m.info.trained == 1 && m.info.model_version == 7);
    const double acc = Accuracy(m, rows, d.rows);
    CHECK(acc > 0.5);
    // Started again halfway, from nothing left of the first: the same weights
    u.Start(rows, d.rows, 476);
    for (uint32_t i = 0; i < 100; ++i) u.Step();
    cpumodel::Model half;
    CHECK(!u.Weights(half, 7));                     // not done: no weights
    u.Start(rows, d.rows, 476);
    while (u.Step()) {}
    bool same = true;
    for (uint32_t k = 0; k < kParams; ++k) same = same && u.Params()[k] == t.Params()[k];
    CHECK(same);
    // Another seed, other weights
    u.Start(rows, d.rows, 477);
    while (u.Step()) {}
    CHECK(u.Params()[0] != t.Params()[0]);
    // A weight that becomes NaN: it stops and keeps nothing
    rows[0].weight = NAN;
    u.Start(rows, d.rows, 476);
    while (u.Step()) {}
    CHECK(u.Failed() && !u.Done() && !u.Weights(half, 7));
    // No rows
    u.Start(rows, 0, 1);
    CHECK(!u.Step() && u.Failed());
    std::printf("cpu learn: %u rows, %u batches, accuracy %.3f\n", d.rows, t.Batches(), acc);
}

static int train_dir(const char* dir, uint32_t seed) {
    static Entry e[kWindow];
    static Row rows[kWindow];
    static Trainer t;
    DirFiles f;
    f.dir = dir;
    uint32_t bad = 0;
    const int32_t n = ReadNewest(f, e, kWindow, bad);
    Dataset d;
    Status s = n < 0 ? Status::NoStore : Build(e, (uint32_t)n, bad, rows, d);
    std::vector<float> w;
    if (s == Status::Idle) {
        t.Start(rows, d.rows, seed);
        while (t.Step()) {}
        cpumodel::Model m;
        if (t.Weights(m, 1)) {
            s = Status::Done;
            for (uint32_t k = 0; k < kParams; ++k) w.push_back((float)t.Params()[k]);
        } else {
            s = Status::NotFinite;
        }
    }
    std::printf("{\"status\": \"%s\", \"records\": %u, \"bad\": %u, \"loads\": %u, \"labelled\": %u, \"rows\": %u, "
                "\"classes\": %u, \"by_label\": [%u, %u, %u, %u, %u]",
                Name(s), d.records, d.bad, d.loads, d.labelled, d.rows, d.classes,
                d.by_label[0], d.by_label[1], d.by_label[2], d.by_label[3], d.by_label[4]);
    if (!w.empty()) {
        std::printf(", \"weights\": [");
        for (size_t k = 0; k < w.size(); ++k) std::printf("%s%.9g", k ? ", " : "", w[k]);
        std::printf("]");
    }
    std::printf("}\n");
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 4 && std::strcmp(argv[1], "--train") == 0) return train_dir(argv[2], (uint32_t)std::strtoul(argv[3], nullptr, 10));
    exp_and_sqrt();
    signal();
    dataset();
    reading();
    training();
    std::printf("cpu learn: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
