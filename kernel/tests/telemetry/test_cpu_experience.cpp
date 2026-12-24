// Host tests of the adaptive service's experiences on disk (#474):
//   cmake --build <build> --target telemetry_tests
#include <process/cpu_experience.hpp>
#include <process/cpu_model.hpp>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace kos::process;
using namespace kos::process::experience;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static adaptive::Record record(uint32_t seq, uint32_t frame_us = 40000, int32_t quota = 1000,
                               uint32_t units = 700, bool ok = true) {
    adaptive::Record r;
    r.seq = seq;
    r.input = ok ? adaptive::Input::Ok : adaptive::Input::Incomplete;
    r.cpus = 2; r.cpu_permille = 950; r.ready_tasks = 4; r.input_events = 3;
    r.frames = 25; r.frame_us = frame_us;
    r.ram_free_kib = 100000; r.ram_total_kib = 131072;
    r.background_permille = 600; r.background_units = units;
    r.quota_permille = quota;
    r.rule.proposed = true; r.rule.delta_pp = -5;
    r.model.proposed = true; r.model.delta_pp = 0;
    return r;
}

// In-memory files, with a write that can be made to fail or to stop halfway
struct MemFiles final : Files {
    std::map<std::string, std::vector<uint8_t>> files;
    bool dir_ok = true;
    int fail_after = -1;           // writes left before one fails
    int cut_after = -1;            // writes left before one stops halfway
    int32_t Size(const char* p) override {
        auto it = files.find(p);
        return it == files.end() ? -1 : (int32_t)it->second.size();
    }
    int32_t ReadAt(const char* p, uint32_t off, uint8_t* buf, uint32_t len) override {
        auto it = files.find(p);
        if (it == files.end()) return -1;
        if (off >= it->second.size()) return 0;
        uint32_t n = std::min<uint32_t>(len, (uint32_t)it->second.size() - off);
        std::memcpy(buf, it->second.data() + off, n);
        return (int32_t)n;
    }
    bool Write(const char* p, const uint8_t* d, uint32_t len, bool append) override {
        if (fail_after == 0) return false;
        if (fail_after > 0) --fail_after;
        auto& f = files[p];
        if (!append) f.clear();
        if (cut_after == 0) { f.insert(f.end(), d, d + len / 2 + 7); cut_after = -1; return false; }
        if (cut_after > 0) --cut_after;
        f.insert(f.end(), d, d + len);
        return true;
    }
    bool MakeDir(const char*) override { return dir_ok; }
};

static std::vector<Entry> read_all(MemFiles& m) {
    std::vector<Entry> out;
    for (uint32_t s = 0; s < kSegments; ++s) {
        char path[32];
        SegmentPath(s, path);
        auto it = m.files.find(path);
        if (it == m.files.end()) continue;
        for (size_t o = 0; o + kRecordBytes <= it->second.size(); o += kRecordBytes) {
            Entry e;
            if (Decode(it->second.data() + o, e)) out.push_back(e);
        }
    }
    return out;
}

static void encoding() {
    Entry e;
    CHECK(FromRecord(record(7), Charge::Rule, e));
    e.number = 42; e.boot = 3; e.windows = 5; e.frame_windows = 4; e.mean_frame_us = 39000;
    e.background_units_sum = 3500; e.quota_end_permille = 950;
    uint8_t b[kRecordBytes];
    Encode(e, b);
    Entry d;
    CHECK(Decode(b, d));
    CHECK(d.number == 42 && d.boot == 3 && d.seq == 7 && d.cpus == 2 && d.charge == Charge::Rule);
    CHECK(d.rule_pp == -5 && d.model_pp == 0);
    CHECK(d.cpu_permille == 950 && d.background_permille == 600 && d.quota_permille == 1000);
    CHECK(d.ready_tasks == 4 && d.frame_us == 40000 && d.frames == 25);
    CHECK(d.ram_free_kib == 100000 && d.ram_total_kib == 131072 && d.background_units == 700);
    CHECK(d.windows == 5 && d.frame_windows == 4 && d.mean_frame_us == 39000);
    CHECK(d.background_units_sum == 3500 && d.quota_end_permille == 950 && d.flags == 0);
    CHECK(b[3] == cpumodel::kFeatureVersion);
    // Every damaged byte is caught
    for (uint32_t i = 0; i < kRecordBytes; ++i) {
        uint8_t c[kRecordBytes];
        std::memcpy(c, b, sizeof c);
        c[i] ^= 0x10;
        CHECK(!Decode(c, d));
    }
    // Values the record never holds are refused even with a right CRC
    Entry bad = e; bad.rule_pp = 3; Encode(bad, b); CHECK(!Decode(b, d));
    bad = e; bad.windows = kHorizon + 1; Encode(bad, b); CHECK(!Decode(b, d));
    bad = e; bad.number = 0; Encode(bad, b); CHECK(!Decode(b, d));
    // No proposal, no frame time, no quota
    adaptive::Record r = record(8, telemetry::kNone, -1);
    r.model.proposed = false;
    CHECK(FromRecord(r, Charge::Nobody, e));
    CHECK(e.frame_us == kNone && e.quota_permille == kNoQuota && e.model_pp == kNoProposal);
    // Only complete samples are steps
    CHECK(!FromRecord(record(9, 1, 1000, 1, false), Charge::Nobody, e));
    CHECK(!FromRecord(record(0), Charge::Nobody, e));
    // Counts too large for the record are clamped, not wrapped
    r = record(10); r.ready_tasks = 70000; r.frames = 1u << 20;
    CHECK(FromRecord(r, Charge::Nobody, e) && e.ready_tasks == 0xFFFE && e.frames == 0xFFFE);
    // A try of the pilot's own (#475) is marked, and reads back
    r = record(12); r.explored = 1;
    CHECK(FromRecord(r, Charge::Rule, e) && e.flags == kExplored);
    { uint8_t b2[kRecordBytes]; Entry d2; e.number = 3; Encode(e, b2); CHECK(Decode(b2, d2) && d2.flags == kExplored); }
    { uint8_t b2[kRecordBytes]; Entry d2; Entry u = e; u.flags = 4; Encode(u, b2); CHECK(!Decode(b2, d2)); }
    // Only counts and times: the input events (and their latency) are not kept
    Entry a, z;
    adaptive::Record r1 = record(11), r2 = record(11);
    r2.input_events = 999; r2.input_p95_us = 12345;
    FromRecord(r1, Charge::Nobody, a); FromRecord(r2, Charge::Nobody, z);
    uint8_t ba[kRecordBytes], bz[kRecordBytes];
    Encode(a, ba); Encode(z, bz);
    CHECK(std::memcmp(ba, bz, kRecordBytes) == 0);
}

static void horizon() {
    Horizon h;
    Entry out[kWait + 1];
    std::vector<Entry> got;
    // Frame times 10, 20, ... ms; quota lowered from seq 3
    for (uint32_t s = 1; s <= 12; ++s) {
        const uint32_t n = h.Push(record(s, s * 10000, s < 3 ? 1000 : 900, s * 100), Charge::Rule, out);
        got.insert(got.end(), out, out + n);
    }
    CHECK(got.size() == 12 - kWait);
    CHECK(h.Waiting() == kWait);
    // Step 1's outcome: window 2 left out (the change ran for part of it), then 3..7
    CHECK(got[0].seq == 1 && got[0].windows == kHorizon && got[0].frame_windows == kHorizon && got[0].flags == 0);
    CHECK(got[0].mean_frame_us == (30 + 40 + 50 + 60 + 70) * 1000 / 5);
    CHECK(got[0].background_units_sum == 300 + 400 + 500 + 600 + 700);
    CHECK(got[0].quota_permille == 1000 && got[0].quota_end_permille == 900);
    CHECK(got[0].charge == Charge::Rule);
    for (size_t i = 0; i < got.size(); ++i) CHECK(got[i].seq == i + 1);

    // A gap ends the steps waiting as partial
    got.clear();
    uint32_t n = h.Push(record(20), Charge::Nobody, out);
    got.insert(got.end(), out, out + n);
    CHECK(n == kWait);
    for (auto& e : got) CHECK(e.flags & kPartial);
    CHECK(got.front().seq == 7 && got.front().windows == kHorizon - 1);
    CHECK(got.back().seq == 12 && got.back().windows == 0 && got.back().mean_frame_us == kNone);
    CHECK(h.Waiting() == 1);

    // An incomplete sample does too, and is no step itself
    h.Push(record(21), Charge::Nobody, out);
    n = h.Push(record(22, 1, 1000, 1, false), Charge::Nobody, out);
    CHECK(n == 2 && out[0].seq == 20 && out[0].windows == 0 && out[1].seq == 21 && out[1].windows == 0);
    CHECK(h.Waiting() == 0);
    // ...and the next complete one starts again without seeing the gap as a window
    CHECK(h.Push(record(23), Charge::Nobody, out) == 0 && h.Waiting() == 1);

    // Windows with no frame time count, but not in the mean
    Horizon g;
    g.Push(record(1), Charge::Nobody, out);
    for (uint32_t s = 2; s <= 7; ++s) {
        n = g.Push(record(s, s % 2 ? telemetry::kNone : 30000), Charge::Nobody, out);
    }
    CHECK(n == 1 && out[0].windows == 5 && out[0].frame_windows == 2 && out[0].mean_frame_us == 30000);

    // A stop: the steps waiting, as partial
    n = g.Flush(out);
    CHECK(n == kWait);
    for (uint32_t i = 0; i < n; ++i)
        CHECK((out[i].flags & kPartial) && out[i].windows == (i < kHorizon - 1 ? kHorizon - 1 - i : 0));
    CHECK(g.Waiting() == 0);
}

// The same record as tools/cpu_experience.py's GOLDEN: both read the same bytes
static void golden() {
    Entry e;
    FromRecord(record(7), Charge::Rule, e);
    e.number = 42; e.boot = 3; e.windows = 5; e.frame_windows = 4; e.mean_frame_us = 39000;
    e.background_units_sum = 3500; e.quota_end_permille = 950;
    uint8_t b[kRecordBytes];
    Encode(e, b);
    static const char kHex[] = "4b5801022a00000003000000070000000201fb00b6035802e8030400409c0000a086010000000200bc0200001900050458980000ac0d0000b60300003b9e838e";
    char hex[2 * kRecordBytes + 1];
    for (uint32_t i = 0; i < kRecordBytes; ++i) std::snprintf(hex + 2 * i, 3, "%02x", b[i]);
    CHECK(std::strcmp(hex, kHex) == 0);
    if (std::strcmp(hex, kHex) != 0) std::printf("  got %s\n", hex);
}

static std::vector<Entry> steps(uint32_t n, uint32_t first_seq = 1) {
    std::vector<Entry> v(n);
    for (uint32_t i = 0; i < n; ++i) { FromRecord(record(first_seq + i), Charge::Nobody, v[i]); v[i].windows = kHorizon; }
    return v;
}

static void store() {
    MemFiles m;
    Store st;
    CHECK(st.Open(m) == Status::Ok && st.Boot() == 1 && st.NextNumber() == 1 && st.Segment() == 0);
    auto v = steps(100);
    CHECK(st.Append(m, v.data(), (uint32_t)v.size()));
    auto all = read_all(m);
    CHECK(all.size() == 100 && all.front().number == 1 && all.back().number == 100 && all.back().boot == 1);

    // The next boot goes on where this one stopped
    Store again;
    CHECK(again.Open(m) == Status::Ok && again.Boot() == 2 && again.NextNumber() == 101);
    CHECK(again.Segment() == 0 && again.SegmentFill() == 100);
    v = steps(10);
    CHECK(again.Append(m, v.data(), 10));
    all = read_all(m);
    CHECK(all.size() == 110 && all.back().number == 110 && all.back().boot == 2);

    // A cut halfway through a write: what was whole stays, the rest goes to the next segment
    m.cut_after = 0;
    v = steps(kBatch);
    CHECK(!again.Append(m, v.data(), kBatch) && again.GetStatus() == Status::WriteFailed);
    Store after_cut;
    CHECK(after_cut.Open(m) == Status::Ok && after_cut.Boot() == 3);
    CHECK(after_cut.Segment() == 1 && after_cut.SegmentFill() == 0);
    const uint32_t whole = (uint32_t)read_all(m).size();
    CHECK(whole >= 110 && whole < 110 + kBatch);
    v = steps(5);
    CHECK(after_cut.Append(m, v.data(), 5));
    all = read_all(m);
    CHECK(all.size() == whole + 5);
    for (size_t i = 1; i < all.size(); ++i) CHECK(all[i].number > all[i - 1].number);

    // A failed write is reported and the store goes on with the next
    m.fail_after = 0;
    v = steps(3);
    CHECK(!after_cut.Append(m, v.data(), 3) && after_cut.GetStatus() == Status::WriteFailed);
    m.fail_after = -1;
    CHECK(after_cut.Append(m, v.data(), 3) && after_cut.GetStatus() == Status::Ok);

    // No directory: nothing is written, and the caller is told
    MemFiles none;
    none.dir_ok = false;
    Store closed;
    CHECK(closed.Open(none) == Status::NoDir && !closed.Append(none, v.data(), 3) && none.files.empty());

    // The ring: never more than kSegments segments, the oldest replaced first
    MemFiles ring;
    Store r;
    CHECK(r.Open(ring) == Status::Ok);
    const uint32_t total = kSegments * kSegmentRecords + kSegmentRecords / 2;
    std::vector<Entry> chunk = steps(kBatch);
    for (uint32_t done = 0; done < total; done += kBatch) CHECK(r.Append(ring, chunk.data(), kBatch));
    CHECK(ring.files.size() == kSegments);
    size_t bytes = 0;
    for (auto& f : ring.files) { CHECK(f.second.size() <= kSegmentRecords * kRecordBytes); bytes += f.second.size(); }
    CHECK(bytes <= (size_t)kSegments * kSegmentRecords * kRecordBytes);
    all = read_all(ring);
    uint32_t lowest = 0xFFFFFFFFu, highest = 0;
    for (auto& e : all) { lowest = std::min(lowest, e.number); highest = std::max(highest, e.number); }
    CHECK(highest == total && lowest == total - (kSegments - 1) * kSegmentRecords - kSegmentRecords / 2 + 1);
    // And it reopens on the segment written last
    Store reopened;
    CHECK(reopened.Open(ring) == Status::Ok && reopened.NextNumber() == total + 1);
    CHECK(reopened.Segment() == 0 && reopened.SegmentFill() == kSegmentRecords / 2);

    char path[32];
    SegmentPath(7, path);
    CHECK(std::strcmp(path, "/var/lib/cpuadapt/exp07.bin") == 0);
}

int main() {
    encoding();
    golden();
    horizon();
    store();
    std::printf("cpu experience: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
