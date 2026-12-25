// Host tests of the learned weights on disk (#477):
//   cmake --build <build> --target telemetry_tests
// With --encode it prints the file of the test weights in hex, for
// tools/cpu_model_file.py to read back.
#include <process/cpu_weights.hpp>
#include <process/cpu_model_testdata.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace kos::process;
using namespace kos::process::weights;
using cpumodel::Status;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failed; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// In-memory files with a power cut: after `ops` changes nothing more is
// written, and the change at the cut stops halfway
struct MemFiles final : experience::Files {
    std::map<std::string, std::vector<uint8_t>> files;
    int ops = -1;
    bool cut = false;
    bool step() {
        if (cut) return false;
        if (ops == 0) { cut = true; return false; }
        if (ops > 0) --ops;
        return true;
    }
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
    bool Write(const char* p, const uint8_t* d, uint32_t len, bool append) override {
        const bool at_cut = !cut && ops == 0;
        if (!step()) {
            if (at_cut) { auto& f = files[p]; if (!append) f.clear(); f.insert(f.end(), d, d + len / 2); }
            return false;
        }
        auto& f = files[p];
        if (!append) f.clear();
        f.insert(f.end(), d, d + len);
        return true;
    }
    bool MakeDir(const char*) override { return true; }
    bool Remove(const char* p) override {
        if (!step()) return false;
        return files.erase(p) == 1;
    }
    bool Rename(const char* from, const char* to) override {
        if (!step()) return false;
        if (!files.count(from) || files.count(to)) return false;
        files[to] = files[from];
        files.erase(from);
        return true;
    }
};

static cpumodel::Model model(uint32_t version, float bias) {
    cpumodel::Model m;
    CHECK(cpumodel::Load(cpumodel::testdata::kWeights, sizeof cpumodel::testdata::kWeights,
                         cpumodel::testdata::kInfo, m) == Status::Ok);
    m.info.model_version = version;
    m.info.trained = 1;
    m.b2[0] = bias;
    return m;
}

static uint32_t crc_of(const cpumodel::Model& m) {
    uint8_t b[kFileBytes];
    Encode(m, b);
    return Checksum(b);
}

static bool same(const cpumodel::Model& a, const cpumodel::Model& b) {
    uint8_t x[kFileBytes], y[kFileBytes];
    Encode(a, x);
    Encode(b, y);
    return std::memcmp(x, y, kFileBytes) == 0;
}

// Re-signs a file after changing it, so that only the change is wrong
static void resign(uint8_t* b) {
    for (int i = 52; i < 56; ++i) b[i] = 0;
    const uint32_t c = cpumodel::Crc32(0, b, kFileBytes);
    for (int i = 0; i < 4; ++i) b[52 + i] = (uint8_t)(c >> (8 * i));
}

static void encoding() {
    const cpumodel::Model a = model(3, 0.25f);
    uint8_t b[kFileBytes];
    Encode(a, b);
    cpumodel::Model d;
    CHECK(Decode(b, kFileBytes, d) == Status::Ok && same(a, d) && d.info.model_version == 3 && d.info.trained == 1);
    for (uint32_t i = 0; i < cpumodel::kInputs; ++i)
        CHECK(d.info.norm.mean[i] == a.info.norm.mean[i] && d.info.norm.scale[i] == a.info.norm.scale[i]);
    // Rejected: truncated, longer, damaged, another feature version, a NaN, another shape
    CHECK(Decode(b, kFileBytes - 1, d) == Status::Truncated);
    std::vector<uint8_t> longer(b, b + kFileBytes);
    longer.push_back(0);
    CHECK(Decode(longer.data(), (uint32_t)longer.size(), d) == Status::BadSize);
    uint8_t x[kFileBytes];
    std::memcpy(x, b, kFileBytes); x[300] ^= 1;
    CHECK(Decode(x, kFileBytes, d) == Status::BadChecksum);
    std::memcpy(x, b, kFileBytes); x[8] = 1; resign(x);
    CHECK(Decode(x, kFileBytes, d) == Status::BadVersion);
    std::memcpy(x, b, kFileBytes);
    const float nan = NAN;
    std::memcpy(x + 200, &nan, 4); resign(x);
    CHECK(Decode(x, kFileBytes, d) == Status::NotFinite);
    std::memcpy(x, b, kFileBytes); x[0] = 'X';
    CHECK(Decode(x, kFileBytes, d) == Status::BadMagic);
    CHECK(Decode(b, 10, d) == Status::Truncated);
}

static void loading() {
    MemFiles f;
    cpumodel::Model got;
    Loaded how;
    CHECK(!Load(f, got, how) && how.learned == Status::NoModel && how.previous == Status::NoModel);
    const cpumodel::Model a = model(1, 0.1f), b = model(2, 0.2f);
    CHECK(Save(f, a));
    CHECK(Load(f, got, how) && how.source == Source::Learned && same(got, a) && how.checksum == crc_of(a));
    CHECK(f.Size(kPrevious) < 0 && f.Size(kTemporary) < 0);
    CHECK(Save(f, b));
    CHECK(Load(f, got, how) && how.source == Source::Learned && how.model_version == 2 && same(got, b));
    // Damaged learned weights: the previous
    f.files[kLearned][100] ^= 0xFF;
    CHECK(Load(f, got, how) && how.source == Source::Previous && how.learned == Status::BadChecksum && same(got, a));
    // Truncated too, and the previous of another feature version: neither
    f.files[kLearned].resize(200);
    std::vector<uint8_t>& p = f.files[kPrevious];
    p[8] = 1; resign(p.data());
    CHECK(!Load(f, got, how) && how.learned == Status::Truncated && how.previous == Status::BadVersion);
    // A save over damaged learned weights keeps the previous as they are
    MemFiles g;
    CHECK(Save(g, a) && Save(g, b));
    g.files[kLearned][100] ^= 0xFF;
    const cpumodel::Model c = model(3, 0.3f);
    CHECK(Save(g, c));
    CHECK(Load(g, got, how) && same(got, c));
    cpumodel::Model prev;
    CHECK(Rollback(g, prev) && same(prev, a));
}

// A cut at every step of a save, then a boot: always valid weights, the old or the new
static void cuts() {
    const cpumodel::Model a = model(1, 0.1f), p = model(9, 0.9f), b = model(2, 0.2f);
    uint32_t points = 0;
    for (int at = 0; at < 20; ++at) {
        MemFiles f;
        CHECK(Save(f, p) && Save(f, a));          // learned a, previous p
        f.ops = at;
        const bool done = Save(f, b);
        if (!f.cut) { CHECK(done); break; }        // more steps than this: the save finished
        ++points;
        f.cut = false; f.ops = -1;                 // the next boot
        Loaded how;
        how.recovered = Recover(f);
        cpumodel::Model got;
        CHECK(Load(f, got, how));
        CHECK(how.source == Source::Learned && (same(got, a) || same(got, b)));
        CHECK(f.Size(kTemporary) < 0);
        // Whichever it is, the other set is still there to go back to
        cpumodel::Model prev;
        if (same(got, b)) CHECK(Rollback(f, prev) && same(prev, a));
    }
    CHECK(points >= 4);
    // And at every step of going back
    for (int at = 0; at < 20; ++at) {
        MemFiles f;
        CHECK(Save(f, p) && Save(f, a));
        f.ops = at;
        cpumodel::Model prev;
        const bool done = Rollback(f, prev);
        if (!f.cut) { CHECK(done && same(prev, p)); break; }
        f.cut = false; f.ops = -1;
        Loaded how;
        Recover(f);
        cpumodel::Model got;
        CHECK(Load(f, got, how) && how.source == Source::Learned && (same(got, a) || same(got, p)));
    }
    std::printf("cpu weights: a cut at each of %u points of a save leaves valid weights\n", points);
}

static void rollback() {
    MemFiles f;
    cpumodel::Model prev, got;
    Loaded how;
    CHECK(!Rollback(f, prev));                      // nothing to go back to
    const cpumodel::Model a = model(1, 0.1f), b = model(2, 0.2f);
    CHECK(Save(f, a) && !Rollback(f, prev));        // still nothing
    CHECK(Save(f, b));
    const std::vector<uint8_t> file_a = f.files[kPrevious], file_b = f.files[kLearned];
    CHECK(Rollback(f, prev) && same(prev, a));
    CHECK(f.files[kLearned] == file_a && f.files[kPrevious] == file_b);    // the bytes exactly
    CHECK(Load(f, got, how) && how.checksum == crc_of(a) && how.model_version == 1);
    CHECK(Rollback(f, prev) && same(prev, b) && f.files[kLearned] == file_b);   // twice: back again
}

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--encode") == 0) {
        uint8_t b[kFileBytes];
        Encode(model(476, 0.5f), b);
        for (uint32_t i = 0; i < kFileBytes; ++i) std::printf("%02x", b[i]);
        std::printf("\n");
        return 0;
    }
    encoding();
    loading();
    cuts();
    rollback();
    std::printf("cpu weights: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
