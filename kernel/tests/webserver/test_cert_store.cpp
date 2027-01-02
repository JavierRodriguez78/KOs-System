// The certificate store's record logic (#620) on a fake disk: staging,
// replacement, a failure at every step (the old record stays), a crash at
// every step (a whole record survives, and the next import works), damaged
// and malformed records, names, removal and listing.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <lib/cert_store.hpp>

namespace store = kos::lib::cert_store;

static int checks = 0, failures = 0;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct Crash {};

struct FakeDisk : store::Disk {
    std::map<std::string, std::vector<uint8_t>> files;
    std::map<std::string, bool> folders;
    int steps = 0;          // mutating calls so far
    int fail_at = 0;        // that call fails (returns an error)
    int crash_at = 0;       // that call never returns (the machine stops)
    bool damage_writes = false;
    bool damage_new_record = false;   // NAME.new becomes NAME.kcs with a byte changed

    static std::string Key(const char* p) {
        std::string s(p);
        for (auto& c : s) if (c >= 'A' && c <= 'Z') c = char(c + 32);
        return s;
    }
    bool Step() {
        ++steps;
        if (crash_at && steps == crash_at) throw Crash{};
        return !(fail_at && steps == fail_at);
    }
    int32_t Size(const char* path, uint32_t& size) override {
        auto it = files.find(Key(path));
        if (it == files.end()) return KOS_SC_E_NOT_FOUND;
        size = uint32_t(it->second.size());
        return KOS_SC_OK;
    }
    int32_t Read(const char* path, uint8_t* buf, uint32_t len) override {
        auto it = files.find(Key(path));
        if (it == files.end()) return KOS_SC_E_IO;
        const uint32_t n = std::min<uint32_t>(len, uint32_t(it->second.size()));
        std::memcpy(buf, it->second.data(), n);
        return int32_t(n);
    }
    int32_t Write(const char* path, const uint8_t* data, uint32_t len, bool append) override {
        if (!Step()) return KOS_SC_E_IO;
        auto& f = files[Key(path)];
        if (!append) f.clear();
        f.insert(f.end(), data, data + len);
        if (damage_writes && !f.empty()) f[f.size() / 2] ^= 0x40;
        return KOS_SC_OK;
    }
    int32_t Rename(const char* from, const char* to) override {
        if (!Step()) return KOS_SC_E_IO;
        auto it = files.find(Key(from));
        if (it == files.end() || files.count(Key(to))) return KOS_SC_E_IO;
        files[Key(to)] = it->second;
        files.erase(Key(from));
        if (damage_new_record && Key(from).size() > 4 && !Key(from).compare(Key(from).size() - 4, 4, ".new"))
            files[Key(to)][files[Key(to)].size() / 3] ^= 0x10;
        return KOS_SC_OK;
    }
    int32_t Remove(const char* path) override {
        if (!Step()) return KOS_SC_E_IO;
        return files.erase(Key(path)) ? KOS_SC_OK : KOS_SC_E_IO;
    }
    int32_t MakeFolder(const char* path) override {
        if (folders.count(Key(path))) return KOS_SC_OK;
        if (!Step()) return KOS_SC_E_IO;
        folders[Key(path)] = true;
        return KOS_SC_OK;
    }
    int32_t Entry(const char* folder, uint32_t index, char* name, uint32_t cap) override {
        if (!folders.count(Key(folder))) return KOS_SC_E_NOT_FOUND;
        const std::string prefix = Key(folder) + "/";
        for (auto& [path, bytes] : files) {
            (void)bytes;
            if (path.compare(0, prefix.size(), prefix) || path.find('/', prefix.size()) != std::string::npos) continue;
            if (index--) continue;
            std::snprintf(name, cap, "%s", path.c_str() + prefix.size());
            return KOS_SC_OK;
        }
        return KOS_SC_E_NOT_FOUND;
    }
};

// A record with recognisable bytes
static std::vector<uint8_t> Record(uint8_t seed, uint32_t cert_len = 3000, uint32_t key_len = 1200) {
    std::vector<uint8_t> payload(cert_len + key_len);
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = uint8_t(seed + i * 7);
    kos_cert_head_t h{};
    h.magic[0] = KOS_CERT_MAGIC0;
    h.magic[1] = KOS_CERT_MAGIC1;
    h.version = 1;
    h.cert_len = cert_len;
    h.key_len = key_len;
    h.checksum = kos_cert_checksum(&h, payload.data());
    std::vector<uint8_t> r(sizeof h);
    std::memcpy(r.data(), &h, sizeof h);
    r.insert(r.end(), payload.begin(), payload.end());
    return r;
}

static int32_t StageAll(FakeDisk& d, const char* name, const std::vector<uint8_t>& rec) {
    for (uint32_t off = 0; off < rec.size(); off += KOS_CERT_CHUNK) {
        const uint32_t n = std::min<uint32_t>(KOS_CERT_CHUNK, uint32_t(rec.size() - off));
        const int32_t r = store::Stage(d, name, off, rec.data() + off, n);
        if (r < 0) return r;
    }
    return KOS_SC_OK;
}

static std::vector<uint8_t> scratch(KOS_CERT_RECORD_MAX);

static int32_t Import(FakeDisk& d, const char* name, const std::vector<uint8_t>& rec) {
    const int32_t r = StageAll(d, name, rec);
    return r < 0 ? r : store::Commit(d, name, scratch.data());
}

static bool Holds(FakeDisk& d, const char* name, const std::vector<uint8_t>& rec) {
    uint32_t size = 0;
    if (store::Load(d, name, scratch.data(), size) < 0) return false;
    return size == rec.size() && !std::memcmp(scratch.data(), rec.data(), size);
}

static void test_import_and_replace() {
    FakeDisk d;
    const auto a = Record(1), b = Record(2, 9000, 3000);
    CHECK(Import(d, "web", a) == KOS_SC_OK);
    CHECK(Holds(d, "web", a));
    CHECK(d.files.count("/etc/tls/web.kcs") && !d.files.count("/etc/tls/web.new") && !d.files.count("/etc/tls/web.old"));
    CHECK(Import(d, "web", b) == KOS_SC_OK);
    CHECK(Holds(d, "web", b));
    CHECK(d.files.size() == 1);
    // The biggest record there may be
    const auto big = Record(3, KOS_CERT_CHAIN_MAX, KOS_CERT_KEY_MAX);
    CHECK(Import(d, "big", big) == KOS_SC_OK && Holds(d, "big", big));
    uint32_t size = 0;
    CHECK(store::Load(d, "none", scratch.data(), size) == KOS_SC_E_NOT_FOUND);
}

// A failure at any step of a replacement: an error, and the old record whole
static void test_failures_keep_the_old_record() {
    const auto a = Record(1), b = Record(2, 5000, 1000);
    int tried = 0;
    for (int at = 1; at < 40; ++at) {
        FakeDisk d;
        CHECK(Import(d, "web", a) == KOS_SC_OK);
        CHECK(StageAll(d, "web", b) == KOS_SC_OK);
        d.steps = 0;
        d.fail_at = at;
        const int32_t r = store::Commit(d, "web", scratch.data());
        const int used = d.steps;
        d.fail_at = 0;
        if (at > used) { CHECK(r == KOS_SC_OK); CHECK(Holds(d, "web", b)); break; }
        ++tried;
        if (r == KOS_SC_OK) CHECK(Holds(d, "web", b));   // only the clean-up of NAME.old failed
        else CHECK(d.files["/etc/tls/web.kcs"] == a && Holds(d, "web", a));   // put back, not only found
        CHECK(Import(d, "web", b) == KOS_SC_OK && Holds(d, "web", b));   // and the next try works
    }
    CHECK(tried >= 3);
}

// The machine stops at any step: a whole record is there afterwards (the
// old or the new one), and a new import works
static void test_crash_at_every_step() {
    const auto a = Record(1), b = Record(2, 4000, 900), c = Record(5);
    int tried = 0;
    for (int at = 1; at < 40; ++at) {
        FakeDisk d;
        CHECK(Import(d, "web", a) == KOS_SC_OK);
        CHECK(StageAll(d, "web", b) == KOS_SC_OK);
        d.steps = 0;
        d.crash_at = at;
        bool crashed = false;
        try { (void)store::Commit(d, "web", scratch.data()); } catch (const Crash&) { crashed = true; }
        d.crash_at = 0;
        if (!crashed) break;
        ++tried;
        CHECK(Holds(d, "web", a) || Holds(d, "web", b));
        CHECK(Import(d, "web", c) == KOS_SC_OK && Holds(d, "web", c));
    }
    CHECK(tried >= 3);
    // A crash in the first import leaves nothing half there
    for (int at = 1; at < 6; ++at) {
        FakeDisk d;
        d.crash_at = at;
        try { (void)Import(d, "web", a); } catch (const Crash&) {}
        d.crash_at = 0;
        uint32_t size = 0;
        const int32_t r = store::Load(d, "web", scratch.data(), size);
        CHECK(r == KOS_SC_E_NOT_FOUND || Holds(d, "web", a));
    }
}

static void test_damaged_and_malformed() {
    const auto a = Record(1);
    {   // bytes changed on the way to the disk: refused, the old record stays
        FakeDisk d;
        CHECK(Import(d, "web", a) == KOS_SC_OK);
        d.damage_writes = true;
        CHECK(Import(d, "web", Record(2)) == KOS_SC_E_FORMAT);
        d.damage_writes = false;
        CHECK(Holds(d, "web", a));
        CHECK(!d.files.count("/etc/tls/web.new"));
    }
    {   // the new record lands damaged: taken away, the old one put back
        FakeDisk d;
        CHECK(Import(d, "web", a) == KOS_SC_OK);
        d.damage_new_record = true;
        CHECK(Import(d, "web", Record(2)) == KOS_SC_E_IO);
        d.damage_new_record = false;
        CHECK(d.files["/etc/tls/web.kcs"] == a && d.files.size() == 1);
    }
    {   // a damaged live record is never handed out
        FakeDisk d;
        CHECK(Import(d, "web", a) == KOS_SC_OK);
        d.files["/etc/tls/web.kcs"][100] ^= 1;
        uint32_t size = 0;
        CHECK(store::Load(d, "web", scratch.data(), size) == KOS_SC_E_FORMAT);
    }
    auto refused = [&](std::vector<uint8_t> rec) {
        FakeDisk d;
        CHECK(Import(d, "web", a) == KOS_SC_OK);
        CHECK(Import(d, "web", rec) == KOS_SC_E_FORMAT);
        CHECK(Holds(d, "web", a));
    };
    auto bad = Record(2);
    bad[0] ^= 1;  refused(bad);                       // magic
    bad = Record(2); bad[8] = 2; refused(bad);         // version
    bad = Record(2); bad.back() ^= 1; refused(bad);    // checksum
    bad = Record(2); bad.pop_back(); refused(bad);     // shorter than its lengths
    bad = Record(2); bad.push_back(0); refused(bad);   // longer
    refused(Record(2, 100, 0));                        // no key
    refused(Record(2, 0, 100));                        // no chain
    bad = std::vector<uint8_t>(a.begin(), a.begin() + 10); refused(bad);   // not even a head
    {   // a chain over the limit is refused as staged
        FakeDisk d;
        CHECK(Import(d, "web", Record(2, KOS_CERT_CHAIN_MAX + 1, 10)) == KOS_SC_E_FORMAT);
    }
    {   // commit with nothing staged
        FakeDisk d;
        CHECK(store::Commit(d, "web", scratch.data()) == KOS_SC_E_ARGUMENT);
    }
}

static void test_staging_rules() {
    FakeDisk d;
    const auto a = Record(1);
    uint8_t bytes[KOS_CERT_CHUNK + 1] = {};
    CHECK(store::Stage(d, "web", 0, bytes, 0) == KOS_SC_E_ARGUMENT);
    CHECK(store::Stage(d, "web", 0, bytes, KOS_CERT_CHUNK + 1) == KOS_SC_E_ARGUMENT);
    CHECK(store::Stage(d, "web", 0, nullptr, 10) == KOS_SC_E_ARGUMENT);
    CHECK(store::Stage(d, "web", 100, bytes, 10) == KOS_SC_E_ARGUMENT);          // nothing staged yet
    CHECK(store::Stage(d, "web", 0, bytes, 10) == KOS_SC_OK);
    CHECK(store::Stage(d, "web", 20, bytes, 10) == KOS_SC_E_ARGUMENT);           // a gap
    CHECK(store::Stage(d, "web", 5, bytes, 10) == KOS_SC_E_ARGUMENT);            // an overlap
    CHECK(store::Stage(d, "web", KOS_CERT_RECORD_MAX - 5, bytes, 10) == KOS_SC_E_TOO_LONG);
    CHECK(store::Stage(d, "web", 0xFFFFFFF0u, bytes, 100) == KOS_SC_E_TOO_LONG);
    CHECK(Import(d, "web", a) == KOS_SC_OK && Holds(d, "web", a));             // offset 0 starts again
    CHECK(StageAll(d, "web", Record(9)) == KOS_SC_OK);
    CHECK(store::Abort(d, "web") == KOS_SC_OK);
    CHECK(!d.files.count("/etc/tls/web.new") && Holds(d, "web", a));
    CHECK(store::Abort(d, "web") == KOS_SC_OK);
}

static void test_names() {
    FakeDisk d;
    const auto a = Record(1);
    const char* bad[] = {"", "Web", "a/b", "..", "../x", "a.b", "a b", "abcdefghijklmnopq", "tls\\x"};
    for (const char* n : bad) {
        CHECK(Import(d, n, a) == KOS_SC_E_ARGUMENT);
        uint32_t size = 0;
        CHECK(store::Load(d, n, scratch.data(), size) == KOS_SC_E_ARGUMENT);
        CHECK(store::Remove(d, n) == KOS_SC_E_ARGUMENT);
    }
    CHECK(d.files.empty());
    CHECK(Import(d, "abcdefghijklmnop", a) == KOS_SC_OK);   // 16
    CHECK(Import(d, "lab_2-x", a) == KOS_SC_OK);
    CHECK(store::Within("/etc/tls") && store::Within("/etc/tls/") && store::Within("/ETC/Tls/web.kcs"));
    CHECK(!store::Within("/etc") && !store::Within("/etc/tlsx") && !store::Within("/home/etc/tls") &&
          !store::Within("/etc/tl"));
}

static void test_remove_and_list() {
    FakeDisk d;
    char name[20];
    CHECK(store::Name(d, 0, name) == KOS_SC_E_NOT_FOUND);       // no folder yet
    CHECK(Import(d, "alpha", Record(1)) == KOS_SC_OK);
    CHECK(Import(d, "beta", Record(2)) == KOS_SC_OK);
    CHECK(StageAll(d, "gamma", Record(3)) == KOS_SC_OK);        // staged only: not a record
    d.files["/etc/tls/readme.txt"] = {1, 2, 3};
    d.files["/etc/tls/bad name.kcs"] = {1};
    d.files["/etc/tls/toolongtoolongtoolong.kcs"] = {1};
    std::vector<std::string> names;
    for (uint32_t i = 0; store::Name(d, i, name) == KOS_SC_OK; ++i) names.push_back(name);
    CHECK(names.size() == 2 && names[0] == "alpha" && names[1] == "beta");
    CHECK(store::Remove(d, "alpha") == KOS_SC_OK);
    CHECK(store::Remove(d, "alpha") == KOS_SC_E_NOT_FOUND);
    uint32_t size = 0;
    CHECK(store::Load(d, "alpha", scratch.data(), size) == KOS_SC_E_NOT_FOUND);
    CHECK(store::Remove(d, "gamma") == KOS_SC_OK && !d.files.count("/etc/tls/gamma.new"));
    CHECK(Holds(d, "beta", Record(2)));
    // the stamp: the live record's checksum, a new one after a replacement
    uint32_t before = 0, after = 0;
    CHECK(store::Stamp(d, "beta", before) == KOS_SC_OK);
    CHECK(Import(d, "beta", Record(7)) == KOS_SC_OK);
    CHECK(store::Stamp(d, "beta", after) == KOS_SC_OK && after != before);
    CHECK(store::Stamp(d, "alpha", after) == KOS_SC_E_NOT_FOUND);
    // A record left only as NAME.old (a crash between the renames) is put back
    d.files["/etc/tls/delta.old"] = Record(4);
    CHECK(Holds(d, "delta", Record(4)) && d.files.count("/etc/tls/delta.kcs") && !d.files.count("/etc/tls/delta.old"));
}

int main() {
    test_import_and_replace();
    test_failures_keep_the_old_record();
    test_crash_at_every_step();
    test_damaged_and_malformed();
    test_staging_rules();
    test_names();
    test_remove_and_list();
    std::printf("certificate store: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
