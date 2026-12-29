// Host tests of SMBIOS discovery (#328) against synthetic physical memory.
#include <hwinfo/smbios.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
using namespace kos::hwinfo::smbios;
using Bytes = std::vector<uint8_t>;

struct Memory final : Reader {
    std::map<uint64_t, Bytes> regions;
    unsigned reads = 0;
    bool Read(uint64_t phys, void* out, uint32_t len) override {
        ++reads;
        for (auto& [base, data] : regions)
            if (phys >= base && phys - base <= data.size() && len <= data.size() - (phys - base)) {
                memcpy(out, data.data() + (phys - base), len);
                return true;
            }
        return false;
    }
    void put(uint64_t at, const Bytes& b) {
        if (b.empty()) return;
        for (auto& [base, data] : regions)
            if (at >= base && at - base + b.size() <= data.size()) {
                memcpy(data.data() + (at - base), b.data(), b.size());
                return;
            }
        regions[at] = b;
    }
};

static void u16(Bytes& b, uint16_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
static void u32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
static void u64(Bytes& b, uint64_t v) { u32(b, uint32_t(v)); u32(b, uint32_t(v >> 32)); }
static void fix(Bytes& b, size_t at, size_t from, size_t len) {
    uint8_t s = 0;
    b[at] = 0;
    for (size_t i = from; i < from + len; ++i) s = uint8_t(s + b[i]);
    b[at] = uint8_t(-s);
}

static Bytes entry2(uint32_t table, uint16_t len, uint8_t eps_len = 0x1F) {
    Bytes b = {'_', 'S', 'M', '_', 0, eps_len, 2, 8};
    u16(b, 0x100); b.push_back(0); for (int i = 0; i < 5; ++i) b.push_back(0);
    for (char c : {'_', 'D', 'M', 'I', '_'}) b.push_back(uint8_t(c));
    b.push_back(0); u16(b, len); u32(b, table); u16(b, 3); b.push_back(0x28);
    fix(b, 0x15, 0x10, 15);
    fix(b, 4, 0, eps_len);
    b.resize(0x20, 0);   // entry points are read 32 bytes at a time
    return b;
}
static Bytes entry3(uint64_t table, uint32_t max) {
    Bytes b = {'_', 'S', 'M', '3', '_', 0, 0x18, 3, 0, 0, 1, 0};
    u32(b, max); u64(b, table);
    fix(b, 5, 0, 0x18);
    b.resize(0x20, 0);
    return b;
}
// type 0 (no strings), type 1 with two strings, end-of-table.
static Bytes table() {
    Bytes t = {0, 4, 0, 0, 0, 0};
    Bytes one = {1, 8, 1, 0, 1, 2, 0, 0};
    t.insert(t.end(), one.begin(), one.end());
    for (const char* s : {"QEMU", "Standard PC \x01  "}) { t.insert(t.end(), s, s + strlen(s)); t.push_back(0); }
    t.push_back(0);
    Bytes end = {127, 4, 2, 0, 0, 0};
    t.insert(t.end(), end.begin(), end.end());
    return t;
}
static Memory bios(const Bytes& at_f5000) {
    Memory m;
    m.regions[kLegacyBase] = Bytes(kLegacySize, 0);
    m.put(0xF5000, at_f5000);
    return m;
}
static Result run(Memory& m, BootInfo b = {Firmware::Bios, 0, false}) {
    static uint8_t buf[kMaxTable];
    return Discover(m, b, buf, sizeof buf);
}

static void legacy() {
    const Bytes t = table();
    Memory m = bios(entry2(0x7FE0000, uint16_t(t.size())));
    m.put(0x7FE0000, t);
    Result r = run(m);
    assert(r.status == Status::Valid && !r.v3 && r.major == 2 && r.minor == 8);
    assert(r.source == Source::LegacyScan && r.entry == 0xF5000 && r.table == 0x7FE0000);
    assert(r.structures == 3 && r.end_marker && r.length == t.size());

    char s[32];
    assert(String(t.data(), uint32_t(t.size()), 6, 1, s, sizeof s) && !strcmp(s, "QEMU"));
    assert(String(t.data(), uint32_t(t.size()), 6, 2, s, sizeof s) && !strcmp(s, "Standard PC ?"));
    assert(!String(t.data(), uint32_t(t.size()), 6, 3, s, sizeof s) && !s[0]);
    assert(!String(t.data(), uint32_t(t.size()), 6, 0, s, sizeof s));
    assert(!String(t.data(), uint32_t(t.size()), 0, 1, s, sizeof s));   // type 0 has no strings
    assert(String(t.data(), uint32_t(t.size()), 6, 1, s, 3) && !strcmp(s, "QE"));

    // SMBIOS 2.1's 0x1E-length entry point is accepted.
    Memory m21 = bios(entry2(0x7FE0000, uint16_t(t.size()), 0x1E));
    m21.put(0x7FE0000, t);
    assert(run(m21).status == Status::Valid);
    puts("legacy 2.x entry point: PASS");
}

static void prefer3() {
    const Bytes t = table();
    Memory m = bios(entry2(0x7FE0000, uint16_t(t.size())));
    m.put(0xF6000, entry3(0x7FF0000, 0x1000));   // max size larger than used
    m.put(0x7FE0000, t);
    Bytes padded = t; padded.resize(0x1000, 0xEE);
    m.put(0x7FF0000, padded);
    Result r = run(m);
    assert(r.status == Status::Valid && r.v3 && r.major == 3 && r.entry == 0xF6000);
    assert(r.table == 0x7FF0000 && r.advertised == 0x1000 && r.length == t.size() && r.end_marker);
    puts("3.x preferred over 2.x, padding after end-of-table: PASS");
}

static void invalid_entries() {
    const Bytes t = table();
    Bytes e = entry2(0x7FE0000, uint16_t(t.size()));
    e[4] ^= 1;                                       // checksum
    Memory a = bios(e); a.put(0x7FE0000, t);
    assert(run(a).status == Status::BadEntry);
    e = entry2(0x7FE0000, uint16_t(t.size()));
    e[0x15] ^= 1; fix(e, 4, 0, 0x1F);                // intermediate checksum only
    Memory b = bios(e); b.put(0x7FE0000, t);
    assert(run(b).status == Status::BadEntry);
    e = entry2(0x7FE0000, uint16_t(t.size()));
    e[5] = 0x40; fix(e, 4, 0, 0x1F);                 // length
    Memory c = bios(e); c.put(0x7FE0000, t);
    assert(run(c).status == Status::BadEntry);
    Bytes e3 = entry3(0x7FE0000, 0x100); e3[0x0A] = 2; fix(e3, 5, 0, 0x18);
    Memory d = bios(e3); d.put(0x7FE0000, t);
    assert(run(d).status == Status::BadEntry);
    // A valid 2.x entry still wins over a broken 3.x one.
    Memory f = bios(entry2(0x7FE0000, uint16_t(t.size()))); f.put(0xF7000, e3); f.put(0x7FE0000, t);
    assert(run(f).status == Status::Valid && !run(f).v3);
    Memory none = bios({});
    assert(run(none).status == Status::Missing);
    Memory unreadable;                               // BIOS area not readable
    assert(run(unreadable).status == Status::Inaccessible);
    puts("invalid, missing and unreadable entry points: PASS");
}

static void ranges() {
    Memory high = bios(entry3(0x100000000ull, 0x100));
    assert(run(high).status == Status::OutOfRange);
    Memory wrap = bios(entry3(0xFFFFF000u, 0x2000));
    assert(run(wrap).status == Status::OutOfRange);
    Memory big = bios(entry3(0x7FE0000, kMaxTable + 1));
    assert(run(big).status == Status::TooLarge);
    Memory absent = bios(entry2(0x7FE0000, 0x80));   // table not readable
    assert(run(absent).status == Status::Inaccessible);
    puts("tables above 4 GiB, wrapping, too large or unreadable: PASS");
}

static void bad_tables() {
    auto check = [](Bytes t, bool v3, uint32_t adv) {
        Memory m = bios(v3 ? entry3(0x7FE0000, adv) : entry2(0x7FE0000, uint16_t(adv)));
        m.put(0x7FE0000, t);
        return run(m).status;
    };
    Bytes t = table();
    Bytes shortlen = t; shortlen[1] = 3;
    assert(check(shortlen, false, uint32_t(t.size())) == Status::BadTable);
    Bytes overlen = t; overlen[1] = 200;
    assert(check(overlen, false, uint32_t(t.size())) == Status::BadTable);
    Bytes unterminated = {1, 8, 1, 0, 1, 2, 0, 0, 'Q', 'E', 'M', 'U'};
    assert(check(unterminated, false, uint32_t(unterminated.size())) == Status::BadTable);
    // 2.x: truncated advertised length cuts a structure.
    assert(check(t, false, uint32_t(t.size() - 3)) == Status::BadTable);
    // 2.x without end-of-table but exact length is accepted.
    Bytes noend(t.begin(), t.end() - 6);
    Memory m = bios(entry2(0x7FE0000, uint16_t(noend.size()))); m.put(0x7FE0000, noend);
    Result r = run(m);
    assert(r.status == Status::Valid && !r.end_marker && r.structures == 2);
    // 3.x without end-of-table and junk after: rejected.
    Bytes junk = noend; junk.resize(noend.size() + 16, 0xEE);
    assert(check(junk, true, uint32_t(junk.size())) == Status::BadTable);
    puts("malformed structure tables: PASS");
}

static Bytes mb2(std::initializer_list<Bytes> tags) {
    Bytes b; u32(b, 0); u32(b, 0);
    for (Bytes t : tags) { while (t.size() % 8) t.push_back(0); b.insert(b.end(), t.begin(), t.end()); }
    u32(b, 0); u32(b, 8);
    const uint32_t n = uint32_t(b.size());
    for (int i = 0; i < 4; ++i) b[i] = uint8_t(n >> (8 * i));
    return b;
}
static Bytes tag(uint32_t type, std::initializer_list<uint64_t> words, bool wide) {
    Bytes t; u32(t, type); u32(t, 0);
    for (uint64_t w : words) wide ? u64(t, w) : u32(t, uint32_t(w));
    const uint32_t n = uint32_t(t.size());
    for (int i = 0; i < 4; ++i) t[4 + i] = uint8_t(n >> (8 * i));
    return t;
}

static void boot_info() {
    assert(ReadBoot(nullptr, 0x2BADB002u).firmware == Firmware::Bios);
    assert(ReadBoot(nullptr, 0x1234).firmware == Firmware::Unknown);
    Bytes plain = mb2({tag(1, {0x6c6c6568}, false)});
    assert(ReadBoot(plain.data(), 0x36d76289u).firmware == Firmware::Bios);
    Bytes efi64 = mb2({tag(12, {0x7F00000}, true)});
    BootInfo b = ReadBoot(efi64.data(), 0x36d76289u);
    assert(b.firmware == Firmware::Uefi && b.efi64 && b.efi_system_table == 0x7F00000);
    Bytes efi32 = mb2({tag(11, {0x7E00000}, false)});
    b = ReadBoot(efi32.data(), 0x36d76289u);
    assert(b.firmware == Firmware::Uefi && !b.efi64 && b.efi_system_table == 0x7E00000);
    Bytes bs = mb2({tag(18, {}, false)});
    assert(ReadBoot(bs.data(), 0x36d76289u).firmware == Firmware::Uefi);
    Bytes broken = efi64; broken[12] = 0xFF;            // tag size beyond the block
    assert(ReadBoot(broken.data(), 0x36d76289u).efi_system_table == 0);
    puts("BIOS/UEFI from the Multiboot information: PASS");
}

static Bytes system_table(bool wide, uint64_t config, uint64_t count) {
    Bytes h = {'I', 'B', 'I', ' ', 'S', 'Y', 'S', 'T'};
    u32(h, 0x20046); u32(h, wide ? 120 : 72); u32(h, 0); u32(h, 0);
    h.resize(wide ? 104 : 64, 0);
    if (wide) { u64(h, count); u64(h, config); } else { u32(h, uint32_t(count)); u32(h, uint32_t(config)); }
    return h;
}
static Bytes config_entry(const uint8_t* guid, uint64_t ptr, bool wide) {
    Bytes e(guid, guid + 16);
    wide ? u64(e, ptr) : u32(e, uint32_t(ptr));
    return e;
}

static void efi() {
    const Bytes t = table();
    const uint8_t other[16] = {1, 2, 3};
    for (bool wide : {true, false}) {
        Memory m;
        Bytes cfg = config_entry(other, 0x1234, wide);
        Bytes two = config_entry(kSmbiosGuid, 0x7D00000, wide), three = config_entry(kSmbios3Guid, 0x7D00100, wide);
        cfg.insert(cfg.end(), two.begin(), two.end());
        cfg.insert(cfg.end(), three.begin(), three.end());
        m.put(0x7F00000, system_table(wide, 0x7F10000, 3));
        m.put(0x7F10000, cfg);
        m.put(0x7D00000, entry2(0x7E00000, uint16_t(t.size())));
        m.put(0x7D00100, entry3(0x7E00000, uint32_t(t.size())));
        m.put(0x7E00000, t);
        Result r = run(m, {Firmware::Uefi, 0x7F00000, wide});
        assert(r.status == Status::Valid && r.source == Source::EfiTable && r.v3 && r.entry == 0x7D00100);
        // Only the 2.x GUID.
        Memory n = m;
        n.put(0x7F10000, [&] { Bytes c = config_entry(other, 0, wide); c.insert(c.end(), two.begin(), two.end());
                               c.insert(c.end(), two.size(), 0); return c; }());
        n.put(0x7F00000, system_table(wide, 0x7F10000, 2));
        r = run(n, {Firmware::Uefi, 0x7F00000, wide});
        assert(r.status == Status::Valid && !r.v3 && r.entry == 0x7D00000);
        // No SMBIOS GUID at all.
        Memory o = m; o.put(0x7F00000, system_table(wide, 0x7F10000, 1));
        assert(run(o, {Firmware::Uefi, 0x7F00000, wide}).status == Status::Missing);
        // Bad signature, too many tables, table above 4 GiB.
        Memory p = m; Bytes bad = system_table(wide, 0x7F10000, 3); bad[0] = 'X'; p.put(0x7F00000, bad);
        assert(run(p, {Firmware::Uefi, 0x7F00000, wide}).status == Status::BadEntry);
        Memory q = m; q.put(0x7F00000, system_table(wide, 0x7F10000, kMaxEfiTables + 1));
        assert(run(q, {Firmware::Uefi, 0x7F00000, wide}).status == Status::BadEntry);
        if (wide) {
            Memory h = m; h.put(0x7F00000, system_table(wide, 0x100000000ull, 3));
            assert(run(h, {Firmware::Uefi, 0x7F00000, wide}).status == Status::OutOfRange);
        }
        // GUID pointing at no entry point.
        Memory g = m; g.put(0x7D00100, Bytes(0x20, 0));
        assert(run(g, {Firmware::Uefi, 0x7F00000, wide}).status == Status::BadEntry);
    }
    Memory empty;
    assert(run(empty, {Firmware::Uefi, 0x100000000ull, true}).status == Status::OutOfRange);
    assert(run(empty, {Firmware::Uefi, 0, true}).status == Status::Missing);
    puts("UEFI configuration table (EFI32 and EFI64): PASS");
}

int main() {
    legacy();
    prefer3();
    invalid_entries();
    ranges();
    bad_tables();
    boot_info();
    efi();
    puts("SMBIOS discovery host tests: PASS");
}
