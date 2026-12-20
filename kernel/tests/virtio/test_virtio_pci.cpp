// Host tests of the VirtIO 1.0 PCI transport and split virtqueues (#45),
// against a simulated device. Run with the address and undefined-behaviour
// sanitizers:   cmake --build <build> --target virtio_tests
//
// The simulated device keeps its common configuration like a real one
// (feature selects, status, per-queue registers), reads the rings from a
// simulated RAM through the physical addresses the driver gave it, and
// answers virtio-gpu GET_DISPLAY_INFO. It runs when the driver relaxes
// while polling, as a real device runs beside the CPU. Knobs make it never
// finish a reset, refuse features, never answer, answer with a bad id or
// length, answer out of order or ask for a reset.

#include <drivers/virtio/virtio_pci.hpp>
#include <drivers/gpu/virtio_gpu_proto.hpp>

#include <cstdio>
#include <cstring>
#include <vector>
#include <deque>
#include <cstdint>
#include <algorithm>

using namespace kos::drivers::virtio;
namespace gpu = kos::drivers::gpu::virtio_gpu;
typedef kos::common::uint64_t u64;   // the host's uint64_t is another type
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;

static int g_failed = 0, g_checks = 0;
#define EXPECT(...) do { ++g_checks; if (!(__VA_ARGS__)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// ---------------------------------------------------------------- config space

struct FakeConfig : ConfigSpace {
    uint8_t b[256] = {};
    FakeConfig() { set16(0x06, 0x10); }          // status: capability list
    void set16(uint32_t o, uint16_t v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); }
    void set32(uint32_t o, uint32_t v) { for (int i = 0; i < 4; ++i) b[o + i] = (uint8_t)(v >> (8 * i)); }
    uint32_t Read32(uint32_t o) override {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= (uint32_t)b[(o & 0xFC) + i] << (8 * i);
        return v;
    }
    // A virtio capability at `at`, linked to `next`
    void cap(uint8_t at, uint8_t next, uint8_t type, uint8_t bar, uint32_t off, uint32_t len, uint32_t mult = 0) {
        b[at] = kPciCapVendor;
        b[at + 1] = next;
        b[at + 2] = type == 2 ? 20 : 16;
        b[at + 3] = type;
        b[at + 4] = bar;
        set32(at + 8, off);
        set32(at + 12, len);
        if (type == 2) set32(at + 16, mult);
    }
    // QEMU's layout: an MSI-X capability first, then common, ISR, device, notify in BAR 4
    void qemu() {
        b[0x34] = 0x98;
        b[0x98] = 0x11; b[0x99] = 0x84;            // MSI-X: not ours, skipped
        cap(0x84, 0x70, 1, 4, 0x0000, 0x1000);
        cap(0x70, 0x60, 3, 4, 0x1000, 0x1000);
        cap(0x60, 0xA8, 4, 4, 0x2000, 0x1000);
        cap(0xA8, 0x40, 2, 4, 0x3000, 0x1000, 4);  // 20 bytes: 0xA8..0xBB
        cap(0x40, 0x00, 5, 0, 0, 0);               // PCI cfg access: ignored
        b[0x40 + 2] = 20;
    }
};

static void test_caps() {
    std::printf("capabilities\n");
    {
        FakeConfig c; c.qemu();
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::Ok);
        EXPECT(k.common.present && k.common.bar == 4 && k.common.offset == 0 && k.common.length == 0x1000);
        EXPECT(k.isr.present && k.isr.offset == 0x1000);
        EXPECT(k.device.present && k.device.offset == 0x2000);
        EXPECT(k.notify.present && k.notify.offset == 0x3000 && k.notify_multiplier == 4);
    }
    {
        FakeConfig c; c.qemu(); c.set16(0x06, 0);
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::NoCapList);
    }
    {
        FakeConfig c; c.qemu(); c.b[0x41] = 0x84;     // the last one points back: a loop
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::BadList);
    }
    {
        FakeConfig c; c.qemu(); c.b[0x34] = 0x20;     // inside the standard header
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::BadList);
    }
    {
        FakeConfig c; c.qemu(); c.b[0x61] = 0x40;     // skip the notify capability (0xA8)
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::Missing);
    }
    {
        FakeConfig c; c.qemu(); c.b[0x88] = 6;        // BAR 6 does not exist
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::BadRegion);
    }
    {
        FakeConfig c; c.qemu(); c.set32(0x84 + 12, 0x20);   // common structure too short
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::BadRegion);
    }
    {
        FakeConfig c; c.qemu(); c.set32(0x84 + 8, 0xFFFFF000u); c.set32(0x84 + 12, 0x2000);  // wraps
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::BadRegion);
    }
    {
        FakeConfig c; c.qemu(); c.b[0xAA] = 16;       // notify capability without its multiplier
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::BadList);
    }
    {
        // A second common structure later in the list: the first is kept
        FakeConfig c; c.qemu(); c.b[0x41] = 0xC0;
        c.cap(0xC0, 0x00, 1, 2, 0x8000, 0x1000);
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::Ok && k.common.bar == 4 && k.common.offset == 0);
    }
    {
        // Without the device structure: optional
        FakeConfig c; c.qemu(); c.b[0x71] = 0xA8;     // ISR links past the device structure to notify
        Caps k;
        EXPECT(ParseCaps(c, &k) == CapResult::Ok && !k.device.present);
    }
}

// ---------------------------------------------------------------- device

struct FakeDevice : RegisterIo {
    // RAM the rings and buffers live in: phys = offset
    std::vector<uint8_t> ram = std::vector<uint8_t>(1 << 20);
    uint32_t clock = 0;

    // Behaviour
    u64 offered = (1ull << 32) | gpu::F_VIRGL | gpu::F_EDID;
    uint16_t num_queues = 2;
    uint16_t queue_max[4] = { 256, 16, 0, 0 };
    bool reset_stuck = false;
    bool refuse_features = false;
    enum Answer { Normal, Never, BadId, TooLong, Reverse } answer = Normal;
    uint32_t delay = 0;                 // Relax calls before answering
    bool needs_reset_on_notify = false;
    uint8_t devcfg[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0 };   // 2 scanouts, 1 capset
    int generation_flips = 0;           // config_generation changes during the next N reads

    // State
    uint8_t status = 0;
    uint32_t dfsel = 0, drfsel = 0;
    u64 driver_features = 0;
    uint16_t qsel = 0;
    struct Q { uint16_t size = 0, enable = 0, notify_off = 0; u64 desc = 0, drv = 0, dev = 0;
               uint16_t seen_avail = 0, used_idx = 0; } q[4];
    std::vector<uint8_t> status_log;
    uint32_t notifies = 0, served = 0, pending_since = 0;
    uint8_t generation = 0;
    uint16_t msix_config = 0;

    FakeDevice() { for (int i = 0; i < 4; ++i) q[i].notify_off = (uint16_t)i; }

    uint8_t* at(u64 phys) { return &ram[(size_t)phys]; }
    DmaBuffer dma(uint32_t off, uint32_t size) { return DmaBuffer{ &ram[off], off, size }; }

    uint32_t NowUs() override { return clock += 10; }
    void Relax() override {
        if (pending_since && ++pending_since > delay + 1) { Serve(); pending_since = 0; }
    }

    uint8_t Read8(Area a, uint32_t o) override {
        if (a == Area::Common && o == common::DEVICE_STATUS) return status;
        if (a == Area::Common && o == common::CONFIG_GENERATION) {
            if (generation_flips > 0) { --generation_flips; ++generation; }
            return generation;
        }
        if (a == Area::Device && o < sizeof devcfg) return devcfg[o];
        return 0;
    }
    uint16_t Read16(Area a, uint32_t o) override {
        if (a != Area::Common) return 0;
        switch (o) {
            case common::NUM_QUEUES: return num_queues;
            case common::QUEUE_SIZE: return qsel < 4 ? (q[qsel].size ? q[qsel].size : queue_max[qsel]) : 0;
            case common::QUEUE_ENABLE: return qsel < 4 ? q[qsel].enable : 0;
            case common::QUEUE_NOTIFY_OFF: return qsel < 4 ? q[qsel].notify_off : 0;
            case common::MSIX_CONFIG: return msix_config;
        }
        return 0;
    }
    uint32_t Read32(Area a, uint32_t o) override {
        if (a == Area::Common && o == common::DEVICE_FEATURE) return (uint32_t)(dfsel ? offered >> 32 : offered);
        return 0;
    }
    void Write8(Area a, uint32_t o, uint8_t v) override {
        if (a != Area::Common || o != common::DEVICE_STATUS) return;
        status_log.push_back(v);
        if (v == 0) {
            if (reset_stuck) return;
            status = 0;
            driver_features = 0;
            for (auto& x : q) { x.enable = 0; x.size = 0; x.seen_avail = x.used_idx = 0; }
            return;
        }
        if ((v & status::FEATURES_OK) && refuse_features) v &= (uint8_t)~status::FEATURES_OK;
        status = v;
    }
    void Write16(Area a, uint32_t o, uint16_t v) override {
        if (a == Area::Notify) {
            ++notifies;
            if (needs_reset_on_notify) status |= status::DEVICE_NEEDS_RESET;
            if (o != q[v].notify_off * 4u) return;           // the multiplier the caps said
            if (!pending_since) pending_since = 1;
            return;
        }
        if (a != Area::Common) return;
        switch (o) {
            case common::QUEUE_SELECT: qsel = v; break;
            case common::QUEUE_SIZE: if (qsel < 4) q[qsel].size = v; break;
            case common::QUEUE_ENABLE: if (qsel < 4) q[qsel].enable = v; break;
            case common::MSIX_CONFIG: msix_config = v; break;
        }
    }
    void Write32(Area a, uint32_t o, uint32_t v) override {
        if (a != Area::Common) return;
        auto half = [&](u64& r, bool hi) { r = hi ? ((r & 0xFFFFFFFFull) | ((u64)v << 32)) : ((r & ~0xFFFFFFFFull) | v); };
        switch (o) {
            case common::DEVICE_FEATURE_SELECT: dfsel = v; break;
            case common::DRIVER_FEATURE_SELECT: drfsel = v; break;
            case common::DRIVER_FEATURE: half(driver_features, drfsel == 1); break;
            case common::QUEUE_DESC: half(q[qsel].desc, false); break;
            case common::QUEUE_DESC + 4: half(q[qsel].desc, true); break;
            case common::QUEUE_DRIVER: half(q[qsel].drv, false); break;
            case common::QUEUE_DRIVER + 4: half(q[qsel].drv, true); break;
            case common::QUEUE_DEVICE: half(q[qsel].dev, false); break;
            case common::QUEUE_DEVICE + 4: half(q[qsel].dev, true); break;
        }
    }

    uint16_t get16(u64 p) { uint16_t v; std::memcpy(&v, at(p), 2); return v; }
    uint32_t get32(u64 p) { uint32_t v; std::memcpy(&v, at(p), 4); return v; }
    u64 get64(u64 p) { u64 v; std::memcpy(&v, at(p), 8); return v; }
    void put16(u64 p, uint16_t v) { std::memcpy(at(p), &v, 2); }
    void put32(u64 p, uint32_t v) { std::memcpy(at(p), &v, 4); }

    // Take every new chain of queue 0 and answer it
    void Serve() {
        Q& Q0 = q[0];
        if (!Q0.enable || !(status & status::DRIVER_OK) || answer == Never) return;
        const uint16_t n = Q0.size;
        std::vector<std::pair<uint16_t, uint32_t>> done;
        while (Q0.seen_avail != get16(Q0.drv + 2)) {
            const uint16_t head = get16(Q0.drv + 4 + 2 * (Q0.seen_avail % n));
            ++Q0.seen_avail;
            std::vector<uint8_t> request;
            std::vector<std::pair<u64, uint32_t>> out;   // writable segments
            uint16_t i = head;
            for (int guard = 0; guard < n; ++guard) {
                const u64 d = Q0.desc + 16u * i;
                const u64 addr = get64(d);
                const uint32_t len = get32(d + 8);
                const uint16_t flags = get16(d + 12);
                if (flags & desc_flags::WRITE) out.push_back({addr, len});
                else request.insert(request.end(), at(addr), at(addr) + len);
                if (!(flags & desc_flags::NEXT)) break;
                i = get16(d + 14);
            }
            // The answer: display info for GET_DISPLAY_INFO, else ERR_UNSPEC
            std::vector<uint8_t> reply;
            gpu::CtrlHeader h = {};
            if (request.size() >= sizeof h) std::memcpy(&h, request.data(), sizeof h);
            if (h.type == gpu::cmd::GET_DISPLAY_INFO) {
                gpu::RespDisplayInfo r = {};
                r.hdr.type = gpu::resp::OK_DISPLAY_INFO;
                r.pmodes[0].enabled = 1;
                r.pmodes[0].r.width = 1024;
                r.pmodes[0].r.height = 768;
                reply.assign((uint8_t*)&r, (uint8_t*)&r + sizeof r);
            } else {
                gpu::CtrlHeader e = {};
                e.type = gpu::resp::ERR_UNSPEC;
                reply.assign((uint8_t*)&e, (uint8_t*)&e + sizeof e);
            }
            uint32_t written = 0;
            for (auto& seg : out) {
                const uint32_t k = std::min<uint32_t>(seg.second, (uint32_t)reply.size() - written);
                std::memcpy(at(seg.first), reply.data() + written, k);
                written += k;
            }
            uint32_t id = head;
            if (answer == BadId) id = (head + 1u) % n;
            if (answer == TooLong) written += 1000;
            done.push_back({(uint16_t)id, written});
            ++served;
        }
        if (answer == Reverse) std::reverse(done.begin(), done.end());
        for (auto& e : done) {
            const u64 el = Q0.dev + 4 + 8u * (Q0.used_idx % n);
            put32(el, e.first);
            put32(el + 4, e.second);
            ++Q0.used_idx;
            put16(Q0.dev + 2, Q0.used_idx);
        }
    }
};

static void test_init() {
    std::printf("initialization\n");
    {
        FakeDevice f;
        Device d;
        EXPECT(d.Init(f, 4, gpu::F_VIRGL, 0) == InitResult::Ok);
        EXPECT(f.status_log.size() >= 3 && f.status_log[0] == 0 && f.status_log[1] == status::ACKNOWLEDGE &&
               f.status_log[2] == (status::ACKNOWLEDGE | status::DRIVER));
        EXPECT(f.status == (status::ACKNOWLEDGE | status::DRIVER | status::FEATURES_OK));
        // VERSION_1 and VIRGL accepted; EDID offered but not wanted
        EXPECT(f.driver_features == ((1ull << 32) | gpu::F_VIRGL));
        EXPECT(d.Features() == f.driver_features && d.Offered() == f.offered && d.NumQueues() == 2);
        EXPECT(f.msix_config == kNoVector);
    }
    {
        FakeDevice f; f.offered = gpu::F_VIRGL;        // a legacy-only device
        Device d;
        EXPECT(d.Init(f, 4, 0, 0) == InitResult::NotModern);
        EXPECT(f.status == 0 && f.status_log.size() >= 2 &&
               (f.status_log[f.status_log.size() - 2] & status::FAILED));   // FAILED, then a reset
    }
    {
        FakeDevice f; f.offered = 1ull << 32;
        Device d;
        EXPECT(d.Init(f, 4, 0, gpu::F_VIRGL) == InitResult::MissingFeature);
    }
    {
        FakeDevice f; f.refuse_features = true;
        Device d;
        EXPECT(d.Init(f, 4, 0, 0) == InitResult::FeaturesRefused);
    }
    {
        FakeDevice f; f.reset_stuck = true; f.status = status::DRIVER_OK;
        Device d;
        const uint32_t t0 = f.clock;
        EXPECT(d.Init(f, 4, 0, 0) == InitResult::ResetTimeout);
        EXPECT(f.clock - t0 >= 100000 && f.clock - t0 < 101000);      // bounded: 100 ms
    }
    {
        // Device configuration, read while its generation changes once
        FakeDevice f;
        Device d;
        d.Init(f, 4, 0, 0);
        gpu::Config c = {};
        f.generation_flips = 1;
        EXPECT(d.ReadDeviceConfig(0, &c, sizeof c) && c.num_scanouts == 2 && c.num_capsets == 1);
        f.generation_flips = 1000;
        EXPECT(!d.ReadDeviceConfig(0, &c, sizeof c));
    }
}

// A ready device with queue 0 set up in RAM at 0x1000, 64 entries
struct Ready {
    FakeDevice f;
    Device d;
    Virtqueue q;
    QueueResult setup;
    explicit Ready(uint16_t entries = 64, uint32_t mem = 4096) {
        d.Init(f, 4, gpu::F_VIRGL, 0);
        setup = d.SetupQueue(0, f.dma(0x1000, mem), entries, &q);
        d.DriverOk();
    }
};

// GET_DISPLAY_INFO through buffers at 0x10000 (command) and 0x11000 (response)
static QueueResult display_info(Ready& r, uint32_t* written, gpu::RespDisplayInfo* out = nullptr,
                                uint32_t timeout = 500000) {
    gpu::CtrlHeader h = {};
    h.type = gpu::cmd::GET_DISPLAY_INFO;
    std::memcpy(r.f.at(0x10000), &h, sizeof h);
    std::memset(r.f.at(0x11000), 0, sizeof(gpu::RespDisplayInfo));
    const Segment segs[2] = { { 0x10000, sizeof h, false }, { 0x11000, sizeof(gpu::RespDisplayInfo), true } };
    const QueueResult res = r.q.Call(segs, 2, timeout, written);
    if (out) std::memcpy(out, r.f.at(0x11000), sizeof *out);
    return res;
}

static void test_queue_setup() {
    std::printf("queue setup\n");
    {
        Ready r;
        EXPECT(r.setup == QueueResult::Ok && r.q.Size() == 64 && r.q.FreeDescriptors() == 64);
        const auto& Q = r.f.q[0];
        EXPECT(Q.size == 64 && Q.enable == 1);
        EXPECT(Q.desc == 0x1000 && Q.drv == 0x1000 + 16 * 64 && Q.dev == 0x1000 + ((16 * 64 + 6 + 2 * 64 + 3) & ~3u));
        EXPECT(Q.dev % 4 == 0 && Q.dev + 6 + 8 * 64 <= 0x1000 + 4096);
        EXPECT(r.f.get16(Q.drv) == 1);          // no interrupts wanted: we poll
        EXPECT(QueueBytes(64) == 16 * 64 + 6 + 2 * 64 + 2 + 6 + 8 * 64);
    }
    {
        Ready r(128, 1024);                      // memory for 32 entries at most
        EXPECT(r.setup == QueueResult::Ok && r.q.Size() == 32 && QueueBytes(32) <= 1024 && QueueBytes(64) > 1024);
    }
    {
        Ready r(64, 40);                         // not even 2 entries
        EXPECT(r.setup == QueueResult::TooSmall);
    }
    {
        FakeDevice f; Device d; Virtqueue q;
        f.queue_max[0] = 100;                    // not a power of two: 64 used
        d.Init(f, 4, 0, 0);
        EXPECT(d.SetupQueue(0, f.dma(0x1000, 4096), 128, &q) == QueueResult::Ok && q.Size() == 64);
        EXPECT(d.SetupQueue(0, f.dma(0x3000, 4096), 64, &q) == QueueResult::AlreadyEnabled);
        Virtqueue q2;
        EXPECT(d.SetupQueue(2, f.dma(0x5000, 4096), 64, &q2) == QueueResult::NoSuchQueue);   // beyond num_queues
        f.num_queues = 3;
        EXPECT(d.SetupQueue(2, f.dma(0x5000, 4096), 64, &q2) == QueueResult::NoSuchQueue);   // num_queues read at init
    }
    {
        FakeDevice f; Device d; Virtqueue q;
        f.queue_max[0] = 0;
        d.Init(f, 4, 0, 0);
        EXPECT(d.SetupQueue(0, f.dma(0x1000, 4096), 64, &q) == QueueResult::NoSuchQueue);
    }
}

static void test_calls() {
    std::printf("commands\n");
    {
        Ready r;
        uint32_t written = 0;
        gpu::RespDisplayInfo di;
        EXPECT(display_info(r, &written, &di) == QueueResult::Ok);
        EXPECT(written == sizeof di && di.hdr.type == gpu::resp::OK_DISPLAY_INFO &&
               di.pmodes[0].enabled == 1 && di.pmodes[0].r.width == 1024 && di.pmodes[0].r.height == 768);
        EXPECT(r.q.FreeDescriptors() == 64 && r.f.notifies == 1);
    }
    {
        // 70000 commands: the 16-bit ring indexes wrap, nothing leaks
        Ready r(8);
        bool ok = true;
        for (int i = 0; i < 70000 && ok; ++i) {
            uint32_t w = 0;
            ok = display_info(r, &w) == QueueResult::Ok && w == sizeof(gpu::RespDisplayInfo) &&
                 r.q.FreeDescriptors() == 8;
        }
        EXPECT(ok && r.f.served == 70000 && r.f.q[0].used_idx == (uint16_t)70000);
    }
    {
        // Several chains in flight, returned in reverse: each Wait finds its own
        Ready r;
        r.f.answer = FakeDevice::Reverse;
        r.f.delay = 1000000;                     // hold until all three are posted
        gpu::CtrlHeader h = {};
        h.type = gpu::cmd::GET_DISPLAY_INFO;
        uint16_t heads[3];
        for (int k = 0; k < 3; ++k) {
            std::memcpy(r.f.at(0x10000 + 0x100 * k), &h, sizeof h);
            const Segment s[2] = { { (u64)(0x10000 + 0x100 * k), sizeof h, false },
                                   { (u64)(0x20000 + 0x1000 * k), sizeof(gpu::RespDisplayInfo), true } };
            EXPECT(r.q.Submit(s, 2, &heads[k]) == QueueResult::Ok);
        }
        EXPECT(r.q.FreeDescriptors() == 64 - 6);
        uint32_t w = 0;
        EXPECT(r.q.Poll(heads[1], &w) == QueueResult::Pending && r.q.FreeDescriptors() == 64 - 6);
        r.f.Serve();
        r.f.pending_since = 0;
        EXPECT(r.q.Wait(heads[1], 1000, &w) == QueueResult::Ok && w == sizeof(gpu::RespDisplayInfo));
        EXPECT(r.q.Wait(heads[0], 1000, &w) == QueueResult::Ok);
        EXPECT(r.q.Poll(heads[2], &w) == QueueResult::Ok && w == sizeof(gpu::RespDisplayInfo));
        EXPECT(r.q.FreeDescriptors() == 64);
        EXPECT(r.q.Wait(heads[2], 1000, &w) == QueueResult::BadChain);      // already collected
        EXPECT(r.q.Poll(heads[2], &w) == QueueResult::BadChain && r.q.Poll(64, &w) == QueueResult::BadChain);
    }
    {
        // An unknown command gets an error response, not a queue failure
        Ready r;
        gpu::CtrlHeader h = {};
        h.type = 0x0999;
        std::memcpy(r.f.at(0x10000), &h, sizeof h);
        const Segment s[2] = { { 0x10000, sizeof h, false }, { 0x11000, sizeof h, true } };
        uint32_t w = 0;
        EXPECT(r.q.Call(s, 2, 500000, &w) == QueueResult::Ok && w == sizeof h);
        EXPECT(((gpu::CtrlHeader*)r.f.at(0x11000))->type == gpu::resp::ERR_UNSPEC);
    }
    {
        // A slow device is waited for, within the timeout
        Ready r;
        r.f.delay = 2000;
        uint32_t w = 0;
        EXPECT(display_info(r, &w) == QueueResult::Ok);
    }
}

static void test_errors() {
    std::printf("errors\n");
    {
        Ready r;
        r.f.answer = FakeDevice::Never;
        uint32_t w = 0;
        const uint32_t t0 = r.f.clock;
        EXPECT(display_info(r, &w, nullptr, 200000) == QueueResult::Timeout);
        EXPECT(r.f.clock - t0 >= 200000 && r.f.clock - t0 < 202000);     // bounded
        EXPECT(r.q.FreeDescriptors() == 62);     // still posted: the device may use them until a reset
        Device& d = r.d;
        d.Fail();
        EXPECT(r.f.status == 0 && r.f.q[0].enable == 0);
    }
    {
        Ready r;
        r.f.answer = FakeDevice::BadId;
        uint32_t w = 0;
        EXPECT(display_info(r, &w) == QueueResult::BadUsed);
    }
    {
        Ready r;
        r.f.answer = FakeDevice::TooLong;        // wrote more than the response buffer
        uint32_t w = 0;
        EXPECT(display_info(r, &w) == QueueResult::BadUsed);
    }
    {
        Ready r;
        r.f.answer = FakeDevice::Never;
        r.f.needs_reset_on_notify = true;
        uint32_t w = 0;
        const uint32_t t0 = r.f.clock;
        EXPECT(display_info(r, &w) == QueueResult::DeviceFailed);
        uint16_t h = 0;
        const Segment one[1] = { { 0x10000, 24, false } };
        EXPECT(r.q.Submit(one, 1, &h) == QueueResult::Ok);
        EXPECT(r.q.Poll(h, &w, false) == QueueResult::Pending && r.q.Poll(h, &w) == QueueResult::DeviceFailed);
        EXPECT(r.f.clock - t0 < 1000);           // noticed at once, not after the timeout
    }
    {
        Ready r(4);
        uint16_t h;
        const Segment five[5] = { { 0x10000, 8, false }, { 0x10008, 8, false }, { 0x10010, 8, false },
                                  { 0x11000, 8, true }, { 0x11008, 8, true } };
        EXPECT(r.q.Submit(five, 5, &h) == QueueResult::Full);
        const Segment backwards[2] = { { 0x11000, 8, true }, { 0x10000, 8, false } };
        EXPECT(r.q.Submit(backwards, 2, &h) == QueueResult::BadChain);
        const Segment empty_len[2] = { { 0x10000, 0, false }, { 0x11000, 8, true } };
        EXPECT(r.q.Submit(empty_len, 2, &h) == QueueResult::BadChain);
        EXPECT(r.q.Submit(five, 0, &h) == QueueResult::BadChain);
        EXPECT(r.q.FreeDescriptors() == 4 && r.f.notifies == 0);   // nothing posted
        EXPECT(r.q.Wait(3, 1000, nullptr) == QueueResult::BadChain);
    }
    {
        Virtqueue q;                             // never set up
        uint16_t h;
        const Segment s[1] = { { 0x10000, 8, false } };
        EXPECT(q.Submit(s, 1, &h) == QueueResult::NoSuchQueue);
    }
}

int main() {
    test_caps();
    test_init();
    test_queue_setup();
    test_calls();
    test_errors();
    std::printf("virtio tests: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
