// Host tests of the PCM service behind <kos/audio.h> (audio_service.cpp).
//
// FakePlatform keeps simulated time: Sleep advances it, runs the service's
// pump every 2 ms (the audiod thread) and lets FakeHw play 48 frames per ms.
// FakeHw records every frame it plays. Writers send a counter (frame n has
// left sample n, right -n), so the played frames must be 1, 2, 3, ... with
// only silence in between. A hook runs "another thread" at a chosen time.
//
//   cmake --build <build> --target audio_tests

#include <audio/audio_service.hpp>

#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace kos::audio;

static int g_failed = 0;
#define EXPECT(...) do { if (!(__VA_ARGS__)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class FakeHw final : public Backend {
public:
    bool present = true;
    uint32_t rate = 48000;
    bool fail_open = false, fail_start = false, failed = false;
    uint32_t capacity = 8192;            // frames the hardware ring holds

    bool open = false, started = false, eod = false, starving = false;
    std::vector<int16_t> fifo;           // written, not played (stereo)
    std::vector<int16_t> played;         // every frame played (stereo)
    uint32_t underruns = 0, opens = 0, closes = 0, writes_closed = 0;
    uint32_t acc = 0;

    bool Describe(Device* d) override {
        if (!present) return false;
        d->rate = rate; d->period_frames = 1024; d->ring_frames = capacity; d->name = "Fake HDA analog out";
        return true;
    }
    bool Open() override {
        if (fail_open || open) return false;
        open = true; started = eod = starving = false; fifo.clear(); underruns = 0; ++opens;
        return true;
    }
    std::function<void()> on_free;       // "another thread" acting while the mixer works
    uint32_t Free() override {
        if (on_free) { auto f = on_free; on_free = nullptr; f(); }
        return open ? capacity - (uint32_t)fifo.size() / 2 : 0;
    }
    uint32_t Write(const int16_t* st, uint32_t frames) override {
        if (!open) { ++writes_closed; return 0; }
        const uint32_t n = frames < Free() ? frames : Free();
        fifo.insert(fifo.end(), st, st + 2 * n);
        if (n) { eod = false; starving = false; }
        return n;
    }
    bool Start() override { if (fail_start) return false; started = true; return true; }
    void EndOfData() override { eod = true; }
    std::function<void()> on_drained;    // "another thread" acting right as the drain ends
    bool Drained() override {
        const bool d = eod && fifo.empty();
        if (d && on_drained) { auto f = on_drained; on_drained = nullptr; f(); }
        return d;
    }
    uint32_t Unplayed() override { return (uint32_t)fifo.size() / 2; }
    uint32_t rewinds = 0, rewound = 0, min_keep = 0xFFFFFFFFu;
    uint32_t Rewind(uint32_t keep, uint32_t max) override {
        if (keep < min_keep) min_keep = keep;
        const uint32_t have = (uint32_t)fifo.size() / 2;
        uint32_t n = have > keep ? have - keep : 0;
        if (n > max) n = max;
        fifo.resize(fifo.size() - 2 * n);
        ++rewinds; rewound += n;
        return n;
    }
    bool Failed() override { return failed; }
    void Close() override { open = started = false; fifo.clear(); ++closes; }

    // One millisecond of playback at the device rate
    void Tick() {
        if (!open || !started) return;
        acc += rate;
        while (acc >= 1000) {
            acc -= 1000;
            if (fifo.size() >= 2) {
                played.push_back(fifo[0]); played.push_back(fifo[1]);
                fifo.erase(fifo.begin(), fifo.begin() + 2);
            } else {
                if (!eod && !starving) { ++underruns; starving = true; }
                played.push_back(0); played.push_back(0);
            }
        }
    }
};

class FakePlatform final : public Platform {
public:
    Service* svc = nullptr;
    FakeHw* hw = nullptr;
    uint32_t owner = 0x1000;
    uint32_t now = 0;
    uint32_t lock_depth = 0, hw_depth = 0, bad = 0;
    uint32_t allocs = 0, fail_after = 0xFFFFFFFFu;
    std::map<void*, uint32_t> live;
    std::vector<std::string> log;
    // "Another thread": runs once when the clock reaches hook_at
    uint32_t hook_at = 0xFFFFFFFFu;
    uint32_t pump_every = 2;                 // ms between pump steps (scheduling latency)
    std::function<void()> hook;

    uint32_t Owner() override { return owner; }
    uint32_t NowMs() override { return now; }
    void Sleep(uint32_t ms) override {
        if (lock_depth) ++bad;                       // never sleep holding the state lock
        Advance(ms);
    }
    uint32_t Lock() override { if (lock_depth) ++bad; ++lock_depth; return 7; }
    void Unlock(uint32_t t) override { if (t != 7 || !lock_depth) ++bad; --lock_depth; }
    void LockHw() override { if (hw_depth || lock_depth) ++bad; ++hw_depth; }
    void UnlockHw() override { if (!hw_depth) ++bad; --hw_depth; }
    void* Alloc(uint32_t bytes) override {
        if (allocs >= fail_after) return nullptr;
        ++allocs;
        void* p = std::malloc(bytes);
        std::memset(p, 0xA5, bytes);
        live[p] = bytes;
        return p;
    }
    void Free(void* p) override {
        auto it = live.find(p);
        if (it == live.end()) { ++bad; return; }
        std::memset(p, 0x5A, it->second);
        std::free(p);
        live.erase(it);
    }
    void Log(const char* line) override { log.push_back(line); }

    // Time passes: the hardware plays, the pump runs every 2 ms
    void Advance(uint32_t ms) {
        for (uint32_t t = 0; t < ms; ++t) {
            ++now;
            hw->Tick();
            if (now % pump_every == 0) svc->Pump();
            if (now >= hook_at && hook) { hook_at = 0xFFFFFFFFu; auto h = hook; hook = nullptr; h(); }
        }
    }
};

struct Rig {
    FakeHw hw;
    FakePlatform p;
    Service s;
    uint32_t next = 1;
    Rig() { p.svc = &s; p.hw = &hw; s.Init(p, hw); }

    kos_audio_stream_desc_t Desc(uint32_t channels = 0, uint32_t buffer = 0, uint32_t start = 0) {
        kos_audio_stream_desc_t d;
        std::memset(&d, 0, sizeof d);
        d.struct_size = sizeof d;
        d.abi_version = KOS_AUDIO_ABI_VERSION;
        d.format.channels = channels;
        d.buffer_frames = buffer;
        d.start_frames = start;
        return d;
    }
    kos_audio_stream_t OpenOk(uint32_t channels = 0, uint32_t buffer = 0, uint32_t start = 0) {
        kos_audio_stream_desc_t d = Desc(channels, buffer, start);
        kos_audio_stream_t h = 0;
        EXPECT(s.Open(&d, &h) == KOS_AUDIO_OK && h != 0);
        return h;
    }
    // Counter frames (stereo: n, -n; mono: n)
    std::vector<int16_t> Counter(uint32_t frames, uint32_t channels = 2) {
        std::vector<int16_t> v;
        uint32_t x = next;
        for (uint32_t i = 0; i < frames; ++i) {
            v.push_back((int16_t)x);
            if (channels == 2) v.push_back((int16_t)-(int32_t)x);
            x = x == 32767 ? 1 : x + 1;
        }
        return v;
    }
    int32_t Write(kos_audio_stream_t h, uint32_t frames, uint32_t timeout, uint32_t channels = 2) {
        std::vector<int16_t> v = Counter(frames, channels);
        const int32_t r = s.Write(h, v.data(), frames, timeout);
        for (int32_t i = 0; i < r; ++i) next = next == 32767 ? 1 : next + 1;
        return r;
    }
    kos_audio_status_t Status(kos_audio_stream_t h, int32_t* rc = nullptr) {
        kos_audio_status_t st;
        std::memset(&st, 0, sizeof st);
        st.struct_size = sizeof st;
        const int32_t r = s.Status(h, &st);
        if (rc) *rc = r;
        return st;
    }
};

// Non-silent played frames are 1, 2, 3, ... (stereo: right is -left); *n counts them
bool CounterIntact(const std::vector<int16_t>& played, uint64_t* n, bool mono = false) {
    uint32_t expect = 1;
    *n = 0;
    for (size_t i = 0; i + 1 < played.size(); i += 2) {
        const int16_t l = played[i], r = played[i + 1];
        if (l == 0 && r == 0) continue;
        const int16_t want_r = mono ? (int16_t)expect : (int16_t)-(int32_t)expect;
        if (l != (int16_t)expect || r != want_r) {
            std::printf("    frame %zu: got %d/%d, expected %u\n", i / 2, l, r, expect);
            return false;
        }
        expect = expect == 32767 ? 1 : expect + 1;
        ++*n;
    }
    return true;
}

uint64_t Played(const kos_audio_status_t& st) { return (uint64_t)st.played_hi << 32 | st.played_lo; }

} // namespace

static void test_no_device() {
    Rig r;
    r.hw.present = false;
    EXPECT(r.s.DeviceCount() == 0);
    kos_audio_device_info_t di;
    std::memset(&di, 0, sizeof di);
    di.struct_size = sizeof di;
    EXPECT(r.s.DeviceInfo(0, &di) == KOS_AUDIO_E_UNAVAILABLE);
    kos_audio_stream_desc_t d = r.Desc();
    kos_audio_stream_t h = 0;
    EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNAVAILABLE && h == 0);
    EXPECT(r.p.live.empty());
}

static void test_device_info() {
    Rig r;
    EXPECT(r.s.DeviceCount() == 1);
    kos_audio_device_info_t di;
    std::memset(&di, 0xEE, sizeof di);
    di.struct_size = 8;
    EXPECT(r.s.DeviceInfo(0, &di) == KOS_AUDIO_E_INVALID);
    EXPECT(r.s.DeviceInfo(0, nullptr) == KOS_AUDIO_E_INVALID);
    di.struct_size = sizeof di;
    EXPECT(r.s.DeviceInfo(1, &di) == KOS_AUDIO_E_UNAVAILABLE);
    EXPECT(r.s.DeviceInfo(0, &di) == KOS_AUDIO_OK);
    EXPECT(di.struct_size == sizeof di && di.id == 1 && di.flags == (KOS_AUDIO_DEV_OUTPUT | KOS_AUDIO_DEV_DEFAULT));
    EXPECT(di.formats == KOS_AUDIO_FORMAT_BIT(KOS_AUDIO_FORMAT_S16LE) && di.rates == (KOS_AUDIO_RATE_44100 | KOS_AUDIO_RATE_48000));
    EXPECT(di.channels_max == 2 && di.preferred.sample_format == 1 && di.preferred.channels == 2 && di.preferred.rate == 48000);
    EXPECT(!di.reserved[0] && !di.reserved[1] && !di.reserved[2] && !di.reserved[3]);
    EXPECT(std::strcmp(di.name, "Fake HDA analog out") == 0);
    Rig q;
    q.hw.rate = 44100;
    EXPECT(q.s.DeviceInfo(0, &di) == KOS_AUDIO_OK && di.rates == (KOS_AUDIO_RATE_44100 | KOS_AUDIO_RATE_48000) && di.preferred.rate == 44100);
    q.hw.rate = 32000;                                       // nothing the API can describe
    EXPECT(q.s.DeviceCount() == 0);
}

static void test_open_validation() {
    Rig r;
    kos_audio_stream_t h = 0;
    kos_audio_stream_desc_t d = r.Desc();
    EXPECT(r.s.Open(nullptr, &h) == KOS_AUDIO_E_INVALID);
    EXPECT(r.s.Open(&d, nullptr) == KOS_AUDIO_E_INVALID);
    d.struct_size = 16;                       EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_INVALID);
    d = r.Desc(); d.reserved[2] = 1;          EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_INVALID);
    d = r.Desc(); d.abi_version = 0;          EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.abi_version = KOS_AUDIO_ABI_VERSION + 1; EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.abi_version = 1;          EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_OK && r.s.Close(h) == KOS_AUDIO_OK);
    h = 0;
    d = r.Desc(); d.flags = 1;                EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.device = 2;               EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNAVAILABLE);
    d = r.Desc(); d.format.sample_format = 2; EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.format.channels = 3;      EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.format.rate = 32000;      EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.format.rate = 22050;      EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    EXPECT(h == 0 && r.p.live.empty() && r.s.OpenStreams() == 0);

    // Zeros get the device's own format; sizes take defaults and clamps
    kos_audio_stream_info_t si;
    std::memset(&si, 0, sizeof si);
    si.struct_size = sizeof si;
    h = r.OpenOk();
    EXPECT(r.s.StreamInfo(h, &si) == KOS_AUDIO_OK);
    EXPECT(si.device == 1 && si.format.sample_format == 1 && si.format.channels == 2 && si.format.rate == 48000);
    EXPECT(si.buffer_frames == Service::kDefaultBufferFrames && si.period_frames == 1024 && si.start_frames == 1024);
    si.struct_size = 4;
    EXPECT(r.s.StreamInfo(h, &si) == KOS_AUDIO_E_INVALID);
    EXPECT(r.s.Close(h) == KOS_AUDIO_OK);
    si.struct_size = sizeof si;
    h = r.OpenOk(1, 10, 0);                                  // mono, buffer below the minimum
    EXPECT(r.s.StreamInfo(h, &si) == KOS_AUDIO_OK && si.format.channels == 1 && si.buffer_frames == KOS_AUDIO_BUFFER_MIN && si.start_frames == KOS_AUDIO_BUFFER_MIN);
    // Mono queue (2 bytes a frame), then the mixer's stereo history of the ring
    EXPECT(r.p.live.size() == 1 && r.p.live.begin()->second == KOS_AUDIO_BUFFER_MIN * 2 + 8192 * 4);
    r.s.Close(h);
    h = r.OpenOk(0, 1000000, 5000);
    EXPECT(r.s.StreamInfo(h, &si) == KOS_AUDIO_OK && si.buffer_frames == KOS_AUDIO_BUFFER_MAX && si.start_frames == 5000);
    r.s.Close(h);
    h = r.OpenOk(0, 300, 1000);                              // start beyond the buffer: clamped
    EXPECT(r.s.StreamInfo(h, &si) == KOS_AUDIO_OK && si.start_frames == 300);
    r.s.Close(h);
    EXPECT(r.p.live.empty() && r.p.bad == 0);
}

static void test_handles_and_limits() {
    Rig r;
    kos_audio_stream_t a = r.OpenOk();
    kos_audio_stream_desc_t d = r.Desc();
    kos_audio_stream_t b = 0;

    // Another process may not use the handle
    r.p.owner = 0x2000;
    kos_audio_status_t st;
    std::memset(&st, 0, sizeof st);
    st.struct_size = sizeof st;
    int16_t fr[4] = {1, 2, 3, 4};
    uint32_t v;
    EXPECT(r.s.Write(a, fr, 1, 0) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Status(a, &st) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Wait(a, 1, 0) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Drain(a, 0) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Stop(a) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.SetVolume(a, 0, 0) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.GetVolume(a, &v, nullptr) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Close(a) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.OpenStreams() == 1);
    r.p.owner = 0x1000;

    EXPECT(r.s.Close(a) == KOS_AUDIO_OK);
    EXPECT(r.s.Close(a) == KOS_AUDIO_E_HANDLE);              // stale
    b = r.OpenOk();                                          // reuses the slot ...
    EXPECT(b != a && (b & 0xFF) == (a & 0xFF));
    EXPECT(r.s.Write(a, fr, 1, 0) == KOS_AUDIO_E_HANDLE);    // ... and the old handle stays dead
    EXPECT(r.s.Status(0, &st) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Status(0xFFFFFFFFu, &st) == KOS_AUDIO_E_HANDLE);
    r.s.Close(b);

    // Limits: KOS_AUDIO_MAX_STREAMS per process, KOS_AUDIO_DEVICE_STREAMS in all
    std::vector<std::pair<uint32_t, kos_audio_stream_t>> open;
    for (uint32_t k = 0; k < KOS_AUDIO_MAX_STREAMS; ++k) open.push_back({0x1000, r.OpenOk()});
    b = 0;
    EXPECT(r.s.Open(&d, &b) == KOS_AUDIO_E_LIMIT && b == 0);
    r.p.owner = 0x2000;
    for (uint32_t k = 0; k < KOS_AUDIO_DEVICE_STREAMS - KOS_AUDIO_MAX_STREAMS; ++k) open.push_back({0x2000, r.OpenOk()});
    r.p.owner = 0x3000;
    EXPECT(r.s.Open(&d, &b) == KOS_AUDIO_E_LIMIT && b == 0);  // the device is full
    EXPECT(r.p.live.size() == KOS_AUDIO_DEVICE_STREAMS);     // refused opens left nothing
    for (auto& o : open) { r.p.owner = o.first; EXPECT(r.s.Close(o.second) == KOS_AUDIO_OK); }
    EXPECT(r.p.live.empty() && r.p.bad == 0);
}

static void test_write_arguments_and_partial() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk(0, 256, 256);
    int16_t fr[2] = {0, 0};
    EXPECT(r.s.Write(h, nullptr, 1, 0) == KOS_AUDIO_E_INVALID);
    EXPECT(r.s.Write(h, fr, 0x80000000u, 0) == KOS_AUDIO_E_INVALID);
    EXPECT(r.s.Write(h, nullptr, 0, 0) == 0);                // nothing to write is not an error
    EXPECT(r.s.Write(h, fr, 0, 0) == 0);
    // Non-blocking: takes what fits, never waits
    const uint32_t t0 = r.p.now;
    EXPECT(r.Write(h, 1000, 0) == 256);
    EXPECT(r.p.now == t0);
    kos_audio_status_t st = r.Status(h);
    EXPECT(st.queued_frames == 256 && st.free_frames == 0 && st.state == KOS_AUDIO_STATE_PLAYING);
    EXPECT(r.Write(h, 10, 0) == 0);                          // full: 0 frames, not an error
    // With a timeout, part of it: 300 ms at 48 kHz frees much more than 256
    EXPECT(r.Write(h, 100000, 300) > 256);
    EXPECT(r.p.now - t0 >= 300 && r.p.now - t0 < 310);
    r.s.Close(h);
    EXPECT(r.p.bad == 0);
}

static void test_play_drain_counter() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk();
    EXPECT(r.Status(h).state == KOS_AUDIO_STATE_STOPPED);
    EXPECT(r.Write(h, 48000 * 2, KOS_AUDIO_FOREVER) == 96000);   // 2 s through an 8192-frame queue
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    kos_audio_status_t st = r.Status(h);
    EXPECT(st.state == KOS_AUDIO_STATE_STOPPED && st.queued_frames == 0 && st.delay_frames == 0);
    EXPECT(Played(st) == 96000 && st.underruns == 0);
    EXPECT(!r.hw.open && r.hw.opens == 1 && r.hw.closes == 1);  // drained: the hardware is released
    uint64_t n;
    EXPECT(CounterIntact(r.hw.played, &n) && n == 96000);
    EXPECT(r.p.now >= 2000 && r.p.now < 2300);               // real time, not more
    EXPECT(r.s.Close(h) == KOS_AUDIO_OK && r.p.live.empty() && r.p.bad == 0 && r.hw.writes_closed == 0);
}

// The service thread may wake late (60-80 ms in QEMU): each step must refill
// the whole hardware ring, not a fixed block
static void test_late_pump_keeps_up() {
    Rig r;
    r.p.pump_every = 60;
    kos_audio_stream_t h = r.OpenOk();
    EXPECT(r.Write(h, 96000, KOS_AUDIO_FOREVER) == 96000);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    kos_audio_status_t st = r.Status(h);
    EXPECT(st.underruns == 0 && Played(st) == 96000);
    uint64_t n;
    EXPECT(CounterIntact(r.hw.played, &n) && n == 96000);
    r.s.Close(h);
}

static void test_mono_widened() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk(1);
    EXPECT(r.Write(h, 5000, KOS_AUDIO_FOREVER, 1) == 5000);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    uint64_t n;
    EXPECT(CounterIntact(r.hw.played, &n, true) && n == 5000);
    r.s.Close(h);
}

static void test_start_threshold_and_wait() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk(0, 4096, 3000);
    EXPECT(r.Write(h, 2000, 0) == 2000);
    r.p.Advance(100);
    EXPECT(r.Status(h).state == KOS_AUDIO_STATE_STOPPED && !r.hw.open);   // short of start_frames: waits
    // A stopped stream frees no room: wait ends at the timeout with 0
    const uint32_t t0 = r.p.now;
    EXPECT(r.s.Wait(h, 3000, 50) == 0 && r.p.now - t0 >= 50);
    EXPECT(r.s.Wait(h, 2000, 0) == 2096);                    // already free: no waiting
    EXPECT(r.s.Wait(h, 0, 0) == KOS_AUDIO_E_INVALID);
    EXPECT(r.s.Wait(h, 4097, 0) == KOS_AUDIO_E_INVALID);
    EXPECT(r.Write(h, 1000, 0) == 1000);                     // reaches 3000: starts by itself
    EXPECT(r.Status(h).state == KOS_AUDIO_STATE_PLAYING);
    EXPECT(r.s.Wait(h, 4096, 1000) == 4096);                 // playing: room comes
    r.s.Close(h);
}

static void test_drain_cases() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk();
    EXPECT(r.s.Drain(h, 0) == KOS_AUDIO_OK);                 // empty and stopped: nothing to do
    EXPECT(r.Write(h, 100, 0) == 100);                       // under start_frames
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK); // drain starts it
    EXPECT(Played(r.Status(h)) == 100);
    // Timeout: the drain goes on, a second call keeps waiting
    EXPECT(r.Write(h, 8000, 0) == 8000);
    EXPECT(r.s.Drain(h, 10) == KOS_AUDIO_E_TIMEOUT);
    EXPECT(r.Status(h).state == KOS_AUDIO_STATE_DRAINING);
    // Frames written during a drain are played as part of it
    EXPECT(r.Write(h, 3000, KOS_AUDIO_FOREVER) == 3000);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    kos_audio_status_t st = r.Status(h);
    EXPECT(Played(st) == 11100 && st.underruns == 0 && st.state == KOS_AUDIO_STATE_STOPPED);
    // After a finished drain, writes start it again the same way
    EXPECT(r.Write(h, 2000, 0) == 2000);
    EXPECT(r.Status(h).state == KOS_AUDIO_STATE_PLAYING);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    uint64_t n;
    EXPECT(CounterIntact(r.hw.played, &n) && n == 13100);
    r.s.Close(h);
    EXPECT(r.p.bad == 0);
}

// A write that arrives just as the hardware finishes draining is not lost:
// the stream keeps draining and plays it
static void test_write_racing_the_end_of_a_drain() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk();
    EXPECT(r.Write(h, 3000, 0) == 3000);
    r.hw.on_drained = [&] { EXPECT(r.Write(h, 500, 0) == 500); };
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    kos_audio_status_t st = r.Status(h);
    EXPECT(st.state == KOS_AUDIO_STATE_STOPPED && st.queued_frames == 0 && Played(st) == 3500);
    uint64_t n;
    EXPECT(CounterIntact(r.hw.played, &n) && n == 3500);
    r.s.Close(h);
}

static void test_stop_silences_at_once() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk(0, 20000);
    EXPECT(r.Write(h, 20000, 0) == 20000);
    r.p.Advance(100);
    EXPECT(r.hw.open && r.hw.started);
    const size_t played_before = r.hw.played.size();
    EXPECT(r.s.Stop(h) == KOS_AUDIO_OK);
    EXPECT(!r.hw.open && r.hw.closes == 1);                  // silenced in the caller, not later
    kos_audio_status_t st = r.Status(h);
    EXPECT(st.state == KOS_AUDIO_STATE_STOPPED && st.queued_frames == 0 && st.free_frames == 20000);
    const uint64_t played = Played(st);
    EXPECT(played == played_before / 2);                     // only what was heard
    r.p.Advance(100);
    EXPECT(r.hw.played.size() == played_before && Played(r.Status(h)) == played);
    // The stream stays usable
    EXPECT(r.Write(h, 2000, 0) == 2000 && r.Status(h).state == KOS_AUDIO_STATE_PLAYING);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    EXPECT(Played(r.Status(h)) == played + 2000);
    r.s.Close(h);
    EXPECT(r.p.bad == 0 && r.hw.writes_closed == 0);
}

static void test_other_thread_stops_or_closes() {
    {   // A waiting write returns what it queued when another thread stops
        Rig r;
        kos_audio_stream_t h = r.OpenOk(0, 2048);
        r.p.hook_at = r.p.now + 100;
        r.p.hook = [&] { EXPECT(r.s.Stop(h) == KOS_AUDIO_OK); };
        const int32_t got = r.Write(h, 1000000, KOS_AUDIO_FOREVER);
        EXPECT(got > 2048 && got < 1000000);
        EXPECT(r.p.now - 100 < 5);
        r.s.Close(h);
    }
    {   // ... and on close: the count, or E_HANDLE if nothing was queued
        Rig r;
        kos_audio_stream_t h = r.OpenOk(0, 2048, 2048);
        EXPECT(r.Write(h, 2047, 0) == 2047);                 // not started: no room will come
        r.p.hook_at = r.p.now + 50;
        r.p.hook = [&] { EXPECT(r.s.Close(h) == KOS_AUDIO_OK); };
        EXPECT(r.s.Wait(h, 2048, KOS_AUDIO_FOREVER) == KOS_AUDIO_E_HANDLE);
        EXPECT(r.p.live.empty());
    }
    {   // A waiting drain returns E_STOPPED on stop
        Rig r;
        kos_audio_stream_t h = r.OpenOk();
        EXPECT(r.Write(h, 8000, 0) == 8000);
        r.p.hook_at = r.p.now + 30;
        r.p.hook = [&] { r.s.Stop(h); };
        EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_E_STOPPED);
        EXPECT(r.Status(h).state == KOS_AUDIO_STATE_STOPPED);
        r.p.hook_at = r.p.now + 30;
        EXPECT(r.Write(h, 8000, 0) == 8000);
        r.p.hook = [&] { r.s.Close(h); };
        EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_E_HANDLE);
    }
    {   // A waiting wait returns the free frames on stop
        Rig r;
        kos_audio_stream_t h = r.OpenOk(0, 2048, 2048);
        EXPECT(r.Write(h, 2000, 0) == 2000);
        r.p.hook_at = r.p.now + 20;
        r.p.hook = [&] { r.s.Stop(h); };
        EXPECT(r.s.Wait(h, 2048, KOS_AUDIO_FOREVER) == 2048);
        r.s.Close(h);
        EXPECT(r.p.bad == 0);
    }
}

static void test_underrun_counted_and_recovered() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk();
    EXPECT(r.Write(h, 4800, 0) == 4800);
    r.p.Advance(400);                                        // 100 ms of sound, then 300 ms dry
    kos_audio_status_t st = r.Status(h);
    EXPECT(st.state == KOS_AUDIO_STATE_PLAYING && st.underruns == 1);
    EXPECT(Played(st) == 4800);                              // silence is not "played"
    EXPECT(r.Write(h, 4800, KOS_AUDIO_FOREVER) == 4800);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    st = r.Status(h);
    EXPECT(st.underruns == 1 && Played(st) == 9600);
    uint64_t n;
    EXPECT(CounterIntact(r.hw.played, &n) && n == 9600);
    r.s.Close(h);
}

static void test_delay_estimate() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk(0, 20000);
    EXPECT(r.Write(h, 20000, 0) == 20000);
    r.p.Advance(50);                                         // 2400 played, the ring holds 8192
    kos_audio_status_t st = r.Status(h);
    EXPECT(st.delay_frames + Played(st) >= 20000 - 100 && st.delay_frames + Played(st) <= 20000);
    EXPECT(st.queued_frames == 20000 - (uint32_t)Played(st) - (st.delay_frames - st.queued_frames));
    r.s.Close(h);
}

static void test_process_exit() {
    Rig r;
    r.p.owner = 0xA000;
    kos_audio_stream_t h = r.OpenOk();
    EXPECT(r.Write(h, 8000, 0) == 8000);
    r.p.Advance(50);
    EXPECT(r.hw.open);
    r.p.owner = 0xB000;                                      // the kernel, running the cleanup
    EXPECT(r.s.ProcessExit(0xC000) == 0);                    // another process: nothing
    EXPECT(r.s.ProcessExit(0xA000) == 1);
    EXPECT(!r.hw.open && r.p.live.empty() && r.s.OpenStreams() == 0);
    EXPECT(!r.p.log.empty() && r.p.log.back().find("exiting process") != std::string::npos);
    kos_audio_stream_t b = r.OpenOk();                       // the device is free again
    r.p.owner = 0xA000;
    kos_audio_status_t st;
    std::memset(&st, 0, sizeof st);
    st.struct_size = sizeof st;
    EXPECT(r.s.Status(h, &st) == KOS_AUDIO_E_HANDLE);
    r.p.owner = 0xB000;
    r.s.Close(b);
    EXPECT(r.p.bad == 0);
}

static void test_deferred_close() {
    Rig r;
    const auto h = r.OpenOk();
    EXPECT(r.Write(h, 8000, 0) == 8000);
    r.p.Advance(20);
    EXPECT(r.hw.open);
    r.p.owner = 0x2000;
    EXPECT(r.s.CloseDeferred(h) == KOS_AUDIO_E_HANDLE);
    r.p.owner = 0x1000;
    EXPECT(r.s.CloseDeferred(h) == KOS_AUDIO_OK);
    EXPECT(r.s.CloseDeferred(h) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.Write(h, 1, 0) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.hw.open && r.s.OpenStreams() == 1); // no hardware work in syscall
    r.s.Pump();
    EXPECT(!r.hw.open && r.s.OpenStreams() == 0 && r.p.live.empty());

    const auto next = r.OpenOk();
    EXPECT(next != h && r.s.CloseDeferred(next) == KOS_AUDIO_OK);
    r.p.owner = 0x2000;
    EXPECT(r.s.ProcessExit(0x1000) == 1); // exit wins the race against audiod
    r.s.Pump();
    EXPECT(!r.hw.open && r.s.OpenStreams() == 0 && r.p.live.empty() && r.p.bad == 0);
}

static void test_device_errors() {
    {   // The hardware fails while playing
        Rig r;
        kos_audio_stream_t h = r.OpenOk();
        EXPECT(r.Write(h, 4000, 0) == 4000);
        r.p.Advance(20);
        r.hw.failed = true;
        r.p.Advance(10);
        int32_t rc;
        kos_audio_status_t st = r.Status(h, &rc);
        EXPECT(rc == KOS_AUDIO_E_DEVICE && st.state == KOS_AUDIO_STATE_ERROR && !r.hw.open);
        EXPECT(r.Write(h, 10, 0) == KOS_AUDIO_E_DEVICE);
        EXPECT(r.s.Drain(h, 0) == KOS_AUDIO_E_DEVICE);
        EXPECT(r.s.Wait(h, 1, 0) == KOS_AUDIO_E_DEVICE);
        EXPECT(r.s.Stop(h) == KOS_AUDIO_E_DEVICE);
        kos_audio_stream_info_t si;
        std::memset(&si, 0, sizeof si);
        si.struct_size = sizeof si;
        EXPECT(r.s.StreamInfo(h, &si) == KOS_AUDIO_E_DEVICE);
        EXPECT(r.s.Close(h) == KOS_AUDIO_OK && r.p.live.empty());
        EXPECT(r.p.log.size() == 1);
    }
    {   // The output cannot be opened (hdatone has it, for example)
        Rig r;
        r.hw.fail_open = true;
        kos_audio_stream_t h = r.OpenOk();
        EXPECT(r.Write(h, 2000, 0) == 2000);
        r.p.Advance(10);
        EXPECT(r.Status(h).state == KOS_AUDIO_STATE_ERROR);
        EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_E_DEVICE);   // never hangs
        r.s.Close(h);
    }
    {   // ... or not started
        Rig r;
        r.hw.fail_start = true;
        kos_audio_stream_t h = r.OpenOk();
        EXPECT(r.Write(h, 2000, 0) == 2000);
        r.p.Advance(10);
        EXPECT(r.Status(h).state == KOS_AUDIO_STATE_ERROR && !r.hw.open);
        r.s.Close(h);
    }
    {   // No memory for the queue
        Rig r;
        r.p.fail_after = 0;
        kos_audio_stream_desc_t d = r.Desc();
        kos_audio_stream_t h = 0;
        EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_NO_MEMORY && h == 0 && r.s.OpenStreams() == 0);
    }
}

static void test_status_and_info_arguments() {
    Rig r;
    kos_audio_stream_t h = r.OpenOk();
    EXPECT(r.s.Status(h, nullptr) == KOS_AUDIO_E_INVALID);
    kos_audio_status_t st;
    std::memset(&st, 0xEE, sizeof st);
    st.struct_size = 12;
    EXPECT(r.s.Status(h, &st) == KOS_AUDIO_E_INVALID);
    st.struct_size = sizeof st;
    EXPECT(r.s.Status(h, &st) == KOS_AUDIO_OK);
    EXPECT(!st.reserved[0] && !st.reserved[1] && !st.reserved[2] && !st.reserved[3] && st.played_hi == 0);
    EXPECT(r.s.StreamInfo(h, nullptr) == KOS_AUDIO_E_INVALID);
    r.s.Close(h);
}

// ---- Mixing (#35) ----------------------------------------------------------

namespace {

// A program writing a counter on one channel (the other is 0), so the mix of
// two of them keeps each one's counter readable on its own channel
struct Src {
    Rig* r;
    uint32_t owner, ch;
    kos_audio_stream_t h = 0;
    uint32_t next = 1;
    uint64_t sent = 0;
    Src(Rig& rig, uint32_t owner_, uint32_t ch_, uint32_t buffer = 0) : r(&rig), owner(owner_), ch(ch_) {
        r->p.owner = owner;
        h = r->OpenOk(0, buffer);
    }
    // Non-blocking write of up to `frames` (one thread's turn)
    uint32_t Feed(uint32_t frames) {
        std::vector<int16_t> v;
        uint32_t x = next;
        for (uint32_t i = 0; i < frames; ++i) {
            v.push_back(ch == 0 ? (int16_t)x : 0);
            v.push_back(ch == 1 ? (int16_t)x : 0);
            x = x == 32767 ? 1 : x + 1;
        }
        r->p.owner = owner;
        const int32_t w = r->s.Write(h, v.data(), frames, 0);
        for (int32_t i = 0; i < w; ++i) next = next == 32767 ? 1 : next + 1;
        sent += w > 0 ? (uint64_t)w : 0;
        return w > 0 ? (uint32_t)w : 0;
    }
    kos_audio_status_t Status() { r->p.owner = owner; return r->Status(h); }
    int32_t Drain(uint32_t t) { r->p.owner = owner; return r->s.Drain(h, t); }
    int32_t Stop() { r->p.owner = owner; return r->s.Stop(h); }
    int32_t Close() { r->p.owner = owner; return r->s.Close(h); }
    int32_t Volume(uint32_t v, uint32_t m) { r->p.owner = owner; return r->s.SetVolume(h, v, m); }
};

// Two writers taking turns, as two threads would, until each has sent `total`
void FeedBoth(Rig& r, Src& a, uint64_t a_total, Src& b, uint64_t b_total) {
    while (a.sent < a_total || b.sent < b_total) {
        if (a.sent < a_total) a.Feed((uint32_t)std::min<uint64_t>(a_total - a.sent, 4096));
        if (b.sent < b_total) b.Feed((uint32_t)std::min<uint64_t>(b_total - b.sent, 4096));
        r.p.Advance(2);
    }
}

// Each program drains its own stream at the same time (a sequential
// FOREVER drain would leave the others dry meanwhile: underruns)
bool DrainBoth(Src& a, Src& b) {
    a.Drain(0);
    b.Drain(0);
    return a.Drain(KOS_AUDIO_FOREVER) == KOS_AUDIO_OK && b.Drain(KOS_AUDIO_FOREVER) == KOS_AUDIO_OK;
}

// Non-zero samples of channel ch are 1, 2, 3, ... (*n counts them)
bool ChannelIntact(const std::vector<int16_t>& played, uint32_t ch, uint64_t* n, size_t from = 0) {
    uint32_t expect = 1;
    *n = 0;
    for (size_t i = from * 2 + ch; i < played.size(); i += 2) {
        if (played[i] == 0) continue;
        if (played[i] != (int16_t)expect) {
            std::printf("    frame %zu ch %u: got %d, expected %u\n", i / 2, ch, played[i], expect);
            return false;
        }
        expect = expect == 32767 ? 1 : expect + 1;
        ++*n;
    }
    return true;
}

// Frames of channel ch that are not 0, in played frames [from, to)
size_t Heard(const std::vector<int16_t>& played, uint32_t ch, size_t from, size_t to = SIZE_MAX) {
    size_t n = 0;
    for (size_t f = from; f < played.size() / 2 && f < to; ++f) if (played[f * 2 + ch]) ++n;
    return n;
}

// First played frame at or after `from` with channel ch not 0 (or SIZE_MAX)
size_t FirstHeard(const std::vector<int16_t>& played, uint32_t ch, size_t from) {
    for (size_t f = from; f < played.size() / 2; ++f) if (played[f * 2 + ch]) return f;
    return SIZE_MAX;
}

} // namespace

static void test_two_streams_mixed() {
    Rig r;
    Src a(r, 0xA000, 0), b(r, 0xB000, 1);
    FeedBoth(r, a, 96000, b, 72000);                         // 2 s and 1.5 s at once
    EXPECT(a.Drain(KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    EXPECT(b.Drain(KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    uint64_t n;
    EXPECT(ChannelIntact(r.hw.played, 0, &n) && n == 96000);  // every frame of each, once, in order
    EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == 72000);
    kos_audio_status_t sa = a.Status(), sb = b.Status();
    // B ran out half a second before its drain: that gap is its one underrun
    EXPECT(Played(sa) == 96000 && Played(sb) == 72000 && sa.underruns == 0 && sb.underruns == 1);
    EXPECT(r.hw.opens == 1 && !r.hw.open);                   // one hardware session for both
    EXPECT(r.p.now < 2300);                                  // played together, not one after the other
    a.Close(); b.Close();
    EXPECT(r.p.live.empty() && r.p.bad == 0 && r.s.Clipped() == 0);
}

// Same samples on both channels, `frames` of value v (stereo)
static int32_t WriteConst(Rig& r, kos_audio_stream_t h, int16_t v, uint32_t frames, uint32_t timeout) {
    std::vector<int16_t> buf(frames * 2, v);
    return r.s.Write(h, buf.data(), frames, timeout);
}

static void test_saturation() {
    Rig r;
    kos_audio_stream_t a = r.OpenOk(0, 9600), b = r.OpenOk(0, 9600);
    EXPECT(WriteConst(r, a, 30000, 4800, 0) == 4800);
    EXPECT(WriteConst(r, b, 20000, 4800, 0) == 4800);
    EXPECT(WriteConst(r, a, -30000, 4800, 0) == 4800);
    EXPECT(WriteConst(r, b, -20000, 4800, 0) == 4800);
    EXPECT(r.s.Drain(a, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK && r.s.Drain(b, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    size_t hi = 0, lo = 0, other = 0;
    for (int16_t x : r.hw.played) {
        if (x == 32767) ++hi; else if (x == -32768) ++lo; else if (x) ++other;
    }
    EXPECT(hi == 9600 && lo == 9600 && other == 0);          // clipped, never wrapped round
    EXPECT(r.s.Clipped() == 19200);
    r.s.Close(a); r.s.Close(b);
}

static void test_volume_and_mute() {
    Rig r;
    uint32_t v = 1, m = 1;
    kos_audio_stream_t h = r.OpenOk(0, 48000);
    EXPECT(r.s.GetVolume(h, &v, &m) == KOS_AUDIO_OK && v == KOS_AUDIO_VOLUME_UNITY && m == 0);
    EXPECT(r.s.GetVolume(h, nullptr, nullptr) == KOS_AUDIO_OK);
    EXPECT(r.s.SetVolume(h, KOS_AUDIO_VOLUME_UNITY + 1, 0) == KOS_AUDIO_E_INVALID);
    EXPECT(r.s.SetVolume(h, 0, 2) == KOS_AUDIO_E_INVALID);
    EXPECT(r.s.SetVolume(h, KOS_AUDIO_VOLUME_UNITY / 2, 0) == KOS_AUDIO_OK);
    EXPECT(r.s.GetVolume(h, &v, &m) == KOS_AUDIO_OK && v == KOS_AUDIO_VOLUME_UNITY / 2 && m == 0);
    EXPECT(WriteConst(r, h, 20000, 48000, 0) == 48000);
    r.p.Advance(200);
    EXPECT(r.hw.played.size() > 0 && r.hw.played[0] == 10000 && r.hw.played.back() == 10000);

    // A change is heard within a period, not after the 8192 frames already written
    size_t at = r.hw.played.size() / 2;
    EXPECT(r.s.SetVolume(h, KOS_AUDIO_VOLUME_UNITY / 4, 0) == KOS_AUDIO_OK);
    r.p.Advance(100);
    size_t f = at;
    while (f < r.hw.played.size() / 2 && r.hw.played[f * 2] == 10000) ++f;
    EXPECT(f - at <= 1024 && r.hw.played[f * 2] == 5000 && r.hw.played.back() == 5000);

    // Mute keeps the volume; unmute brings it back as quickly
    at = r.hw.played.size() / 2;
    EXPECT(r.s.SetVolume(h, KOS_AUDIO_VOLUME_UNITY / 4, 1) == KOS_AUDIO_OK);
    r.p.Advance(100);
    EXPECT(Heard(r.hw.played, 0, at) <= 1024 && r.hw.played.back() == 0);
    EXPECT(r.s.GetVolume(h, &v, &m) == KOS_AUDIO_OK && v == KOS_AUDIO_VOLUME_UNITY / 4 && m == 1);
    at = r.hw.played.size() / 2;
    EXPECT(r.s.SetVolume(h, KOS_AUDIO_VOLUME_UNITY / 4, 0) == KOS_AUDIO_OK);
    r.p.Advance(100);
    EXPECT(FirstHeard(r.hw.played, 0, at) - at <= 1024 && r.hw.played.back() == 5000);
    kos_audio_status_t st = r.Status(h);
    EXPECT(st.underruns == 0);                               // muted frames still count as played
    EXPECT(Played(st) + st.queued_frames + (st.delay_frames - st.queued_frames) == 48000);
    r.s.Close(h);
    EXPECT(r.p.bad == 0);
}

static void test_master_volume() {
    {
        Rig r;
        uint32_t v = 0, m = 1;
        EXPECT(r.s.GetMasterVolume(0, &v, &m) == KOS_AUDIO_OK && v == KOS_AUDIO_VOLUME_UNITY && m == 0);
        EXPECT(r.s.GetMasterVolume(2, &v, &m) == KOS_AUDIO_E_UNAVAILABLE);
        EXPECT(r.s.SetMasterVolume(1, KOS_AUDIO_VOLUME_UNITY + 1, 0) == KOS_AUDIO_E_INVALID);
        EXPECT(r.s.SetMasterVolume(1, 0, 7) == KOS_AUDIO_E_INVALID);
        // Master and stream volumes multiply
        EXPECT(r.s.SetMasterVolume(KOS_AUDIO_DEFAULT_DEVICE, KOS_AUDIO_VOLUME_UNITY / 2, 0) == KOS_AUDIO_OK);
        kos_audio_stream_t a = r.OpenOk(0, 20000), b = r.OpenOk(0, 20000);
        EXPECT(r.s.SetVolume(b, KOS_AUDIO_VOLUME_UNITY / 2, 0) == KOS_AUDIO_OK);
        std::vector<int16_t> fa, fb;
        for (int i = 0; i < 20000; ++i) { fa.push_back(8000); fa.push_back(0); fb.push_back(0); fb.push_back(8000); }
        EXPECT(r.s.Write(a, fa.data(), 20000, 0) == 20000 && r.s.Write(b, fb.data(), 20000, 0) == 20000);
        r.p.Advance(100);
        EXPECT(r.hw.played[0] == 4000 && r.hw.played[1] == 2000);
        // Master mute silences every stream within a period
        const size_t at = r.hw.played.size() / 2;
        EXPECT(r.s.SetMasterVolume(1, KOS_AUDIO_VOLUME_UNITY / 2, 1) == KOS_AUDIO_OK);
        r.p.Advance(100);
        EXPECT(Heard(r.hw.played, 0, at) <= 1024 && Heard(r.hw.played, 1, at) <= 1024 && r.hw.played.back() == 0);
        EXPECT(r.s.GetMasterVolume(1, &v, &m) == KOS_AUDIO_OK && v == KOS_AUDIO_VOLUME_UNITY / 2 && m == 1);
        r.s.Close(a); r.s.Close(b);
    }
    {
        Rig r;
        r.hw.present = false;
        uint32_t v;
        EXPECT(r.s.GetMasterVolume(0, &v, nullptr) == KOS_AUDIO_E_UNAVAILABLE);
        EXPECT(r.s.SetMasterVolume(0, 0, 0) == KOS_AUDIO_E_UNAVAILABLE);
    }
}

// Stopping one stream silences it within a period; the other plays on
static void test_stop_one_other_plays_on() {
    Rig r;
    Src a(r, 0xA000, 0), b(r, 0xB000, 1);
    FeedBoth(r, a, 24000, b, 24000);                         // 0.5 s each, at once
    const size_t at = r.hw.played.size() / 2;
    EXPECT(a.Stop() == KOS_AUDIO_OK);
    kos_audio_status_t sa = a.Status();
    EXPECT(sa.state == KOS_AUDIO_STATE_STOPPED && sa.queued_frames == 0);
    FeedBoth(r, a, 24000, b, 96000);
    EXPECT(b.Drain(KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    const size_t after = Heard(r.hw.played, 0, at);
    EXPECT(after <= 1024);                                   // at most one period of A after the stop
    EXPECT(Played(a.Status()) == Heard(r.hw.played, 0, 0));  // what was heard, the last period included
    uint64_t n;
    EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == 96000); // B lost nothing
    EXPECT(b.Status().underruns == 0 && r.hw.opens == 1);
    EXPECT(r.hw.rewinds >= 1 && r.hw.min_keep == 1024);      // never takes back what may be on its way
    a.Close(); b.Close();
    EXPECT(r.p.live.empty() && r.p.bad == 0);
}

// A process that exits takes its stream out of the mix; the other is untouched
static void test_exit_of_one_other_plays_on() {
    Rig r;
    Src a(r, 0xA000, 0), b(r, 0xB000, 1);
    FeedBoth(r, a, 24000, b, 24000);
    const size_t at = r.hw.played.size() / 2;
    r.p.owner = 0x9000;
    EXPECT(r.s.ProcessExit(0xA000) == 1);
    FeedBoth(r, a, 0, b, 96000);
    EXPECT(b.Drain(KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    EXPECT(Heard(r.hw.played, 0, at) <= 1024);
    uint64_t n;
    EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == 96000);
    EXPECT(b.Status().underruns == 0 && r.hw.opens == 1);
    b.Close();
    EXPECT(r.p.live.empty() && r.p.bad == 0);
}

// Volume and mute of one stream leave the other alone
static void test_volume_of_one_other_untouched() {
    Rig r;
    Src a(r, 0xA000, 0), b(r, 0xB000, 1);
    FeedBoth(r, a, 24000, b, 24000);
    EXPECT(a.Volume(0, 1) == KOS_AUDIO_OK);
    FeedBoth(r, a, 48000, b, 48000);
    EXPECT(DrainBoth(a, b));
    uint64_t n;
    EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == 48000);
    EXPECT(ChannelIntact(r.hw.played, 0, &n) && n < 24000 + 1024);
    EXPECT(Played(a.Status()) == 48000 && a.Status().underruns == 0 && b.Status().underruns == 0);
    a.Close(); b.Close();
}

// One stream drains to its end while the other plays on
static void test_drain_one_other_plays_on() {
    Rig r;
    Src a(r, 0xA000, 0), b(r, 0xB000, 1);
    FeedBoth(r, a, 12000, b, 12000);
    // A drains while B keeps writing
    r.p.owner = a.owner;
    EXPECT(r.s.Drain(a.h, 0) == KOS_AUDIO_E_TIMEOUT);
    while (a.Status().state != KOS_AUDIO_STATE_STOPPED && r.p.now < 5000) { b.Feed(4096); r.p.Advance(2); }
    EXPECT(Heard(r.hw.played, 0, 0) == 12000);               // done means heard, not just handed over
    kos_audio_status_t sa = a.Status();
    EXPECT(sa.state == KOS_AUDIO_STATE_STOPPED && Played(sa) == 12000 && sa.underruns == 0);
    EXPECT(r.hw.open && r.hw.opens == 1);                    // B still has the device
    FeedBoth(r, a, 12000, b, 48000);
    EXPECT(b.Drain(KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    uint64_t n;
    EXPECT(ChannelIntact(r.hw.played, 0, &n) && n == 12000);
    EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == 48000 && b.Status().underruns == 0);
    a.Close(); b.Close();
}

// A program that stops writing does not hold the others up: they play on
// time, and it gets the gap (an underrun)
static void test_slow_client_does_not_block() {
    Rig r;
    Src a(r, 0xA000, 0), b(r, 0xB000, 1);
    FeedBoth(r, a, 24000, b, 24000);
    const uint32_t t0 = r.p.now;
    while (a.sent < 48000 + 24000) { a.Feed(4096); r.p.Advance(2); }    // B writes nothing for 1 s
    EXPECT(r.p.now - t0 < 1100);
    kos_audio_status_t sa = a.Status(), sb = b.Status();
    EXPECT(sa.underruns == 0 && sb.underruns == 1 && sb.state == KOS_AUDIO_STATE_PLAYING);
    // B comes back: heard within about a period, not after the ring
    const size_t at = r.hw.played.size() / 2;
    while (b.sent < 24000 + 4800) { b.Feed((uint32_t)(24000 + 4800 - b.sent)); a.Feed(4096); r.p.Advance(2); }
    b.Drain(0);                                              // its last sound: drained, not a gap
    FeedBoth(r, a, a.sent + 4800, b, b.sent);
    EXPECT(FirstHeard(r.hw.played, 1, at) - at <= 1024 + 2 * 48);
    EXPECT(DrainBoth(a, b));
    uint64_t n;
    EXPECT(ChannelIntact(r.hw.played, 0, &n) && n == a.sent);
    EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == 24000 + 4800);
    EXPECT(a.Status().underruns == 0 && b.Status().underruns == 1);
    EXPECT(Played(b.Status()) == 24000 + 4800);
    a.Close(); b.Close();
}

// A stream that starts while another plays is heard within about a period
static void test_join_latency() {
    Rig r;
    Src a(r, 0xA000, 0);
    while (a.sent < 24000) { a.Feed(4096); r.p.Advance(2); }
    EXPECT(r.hw.fifo.size() / 2 > 4096);                     // the ring is well ahead
    Src b(r, 0xB000, 1);
    const size_t at = r.hw.played.size() / 2;
    EXPECT(b.Feed(4800) == 4800 && b.Drain(0) == KOS_AUDIO_E_TIMEOUT);   // a short sound
    FeedBoth(r, a, 48000, b, 4800);
    EXPECT(FirstHeard(r.hw.played, 1, at) - at <= 1024 + 2 * 48);
    EXPECT(DrainBoth(a, b));
    uint64_t n;
    EXPECT(ChannelIntact(r.hw.played, 0, &n) && n == 48000);
    EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == 4800);
    EXPECT(a.Status().underruns == 0 && b.Status().underruns == 0);
    a.Close(); b.Close();
    EXPECT(r.p.bad == 0);
}

// A stream that joins with less than the hardware holds stays behind the mix;
// its next writes go on right after its last frame: no hole, no underrun
static void test_join_short_then_keep_writing() {
    Rig r;
    Src a(r, 0xA000, 0);
    while (a.sent < 24000) { a.Feed(4096); r.p.Advance(2); }
    Src b(r, 0xB000, 1);
    const size_t at = r.hw.played.size() / 2;
    EXPECT(b.Feed(1500) == 1500);                            // over start_frames, far less than the ring
    while (b.sent < 9600) { b.Feed(300); a.Feed(4096); r.p.Advance(2); }
    b.Drain(0);
    FeedBoth(r, a, 48000, b, b.sent);
    EXPECT(FirstHeard(r.hw.played, 1, at) - at <= 1024 + 2 * 48);
    EXPECT(DrainBoth(a, b));
    uint64_t n;
    EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == 9600);  // every frame of B, once, in order ...
    const size_t first = FirstHeard(r.hw.played, 1, 0);
    EXPECT(Heard(r.hw.played, 1, first, first + 9600) == 9600);   // ... without a hole
    EXPECT(ChannelIntact(r.hw.played, 0, &n) && n == 48000);
    EXPECT(a.Status().underruns == 0 && b.Status().underruns == 0 && Played(b.Status()) == 9600);
    EXPECT(r.hw.rewinds > 2);
    a.Close(); b.Close();
}

// A stream behind the mix whose program writes while the mixer is working
// must not take frames at the mix position (a hole), nor be counted as late:
// it joins again on the next step. Its last write either ends its sound
// (drained at once) or more follows.
static void test_write_while_mixing_behind() {
    for (int last = 0; last < 2; ++last) {
        Rig r;
        Src a(r, 0xA000, 0);
        while (a.sent < 24000) { a.Feed(4096); r.p.Advance(2); }
        Src b(r, 0xB000, 1);
        EXPECT(b.Feed(1500) == 1500);
        a.Feed(4096);
        r.p.Advance(2);                                      // B joins, short: behind
        r.hw.on_free = [&] { EXPECT(b.Feed(3000) == 3000); if (last) b.Drain(0); };   // during the next mix
        a.Feed(4096);
        r.p.Advance(2);
        if (!last) { EXPECT(b.Feed(1000) == 1000); b.Drain(0); }
        while (a.sent < 48000) { a.Feed(4096); r.p.Advance(2); }
        EXPECT(DrainBoth(a, b));
        const size_t first = FirstHeard(r.hw.played, 1, 0);
        const uint64_t total = last ? 4500 : 5500;
        uint64_t n;
        EXPECT(ChannelIntact(r.hw.played, 1, &n) && n == total);
        EXPECT(Heard(r.hw.played, 1, first, first + total) == total);   // no hole
        EXPECT(b.Status().underruns == 0);
        a.Close(); b.Close();
    }
}

// Eight streams at once, mono and stereo, with the pump 60 ms late
// ---- Rate conversion (#36) ----

// A tone that never reaches 0 (silence in the output is then a gap, not
// sound): left 21000 + 10000 sin, right its negative
static std::vector<int16_t> Tone(uint32_t frames, uint32_t rate, uint32_t channels = 2, double hz = 1000) {
    std::vector<int16_t> v;
    for (uint32_t i = 0; i < frames; ++i) {
        const int16_t x = (int16_t)std::lround(21000 + 10000 * std::sin(2 * M_PI * hz * i / rate));
        v.push_back(x);
        if (channels == 2) v.push_back((int16_t)-x);
    }
    return v;
}

// The reference: the whole sound converted at once (stereo out). The
// service, block by block, must give exactly this
static std::vector<int16_t> Converted(const std::vector<int16_t>& in, uint32_t channels, uint32_t rin, uint32_t rout) {
    const uint64_t n = in.size() / channels;
    const uint64_t outs = (n * rout + rin - 1) / rin;
    std::vector<int16_t> o;
    for (uint64_t j = 0; j < outs; ++j) {
        const uint64_t pos = j * rin, i = pos / rout, ph = pos % rout;
        for (uint32_t c = 0; c < 2; ++c) {
            const uint32_t cc = channels == 2 ? c : 0;
            const int64_t x0 = in[i * channels + cc];
            const int64_t x1 = i + 1 < n ? in[(i + 1) * channels + cc] : x0;
            const int64_t v = x0 * rout + (x1 - x0) * (int64_t)ph;
            o.push_back((int16_t)((v >= 0 ? v + rout / 2 : v - (int64_t)(rout / 2)) / (int64_t)rout));
        }
    }
    return o;
}

static std::vector<int16_t> NonSilent(const std::vector<int16_t>& played) {
    std::vector<int16_t> o;
    for (size_t i = 0; i + 1 < played.size(); i += 2)
        if (played[i] || played[i + 1]) { o.push_back(played[i]); o.push_back(played[i + 1]); }
    return o;
}

static kos_audio_stream_t OpenRate(Rig& r, uint32_t rate, uint32_t channels = 2, uint32_t buffer = 0) {
    kos_audio_stream_desc_t d = r.Desc(channels, buffer);
    d.format.rate = rate;
    kos_audio_stream_t h = 0;
    EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_OK && h != 0);
    return h;
}

// Writes v in blocks of odd, varying sizes, not waiting: time passes when
// the queue is full. Checks the status as it goes: the frames played are
// the stream's own, never more than written, never going back
static void WriteBlocks(Rig& r, kos_audio_stream_t h, const std::vector<int16_t>& v, uint32_t channels,
                        uint32_t seed, uint64_t written_before = 0) {
    const uint32_t frames = (uint32_t)(v.size() / channels);
    uint32_t done = 0, x = seed;
    uint64_t last = 0;
    while (done < frames) {
        x = x * 1103515245u + 12345u;
        const uint32_t want = std::min<uint32_t>(frames - done, 1 + (x >> 16) % 2999);
        const int32_t w = r.s.Write(h, v.data() + done * channels, want, 0);
        EXPECT(w >= 0);
        done += w > 0 ? (uint32_t)w : 0;
        if (w < (int32_t)want) r.p.Advance(3);
        const kos_audio_status_t st = r.Status(h);
        EXPECT(Played(st) >= last && Played(st) <= written_before + done);
        last = Played(st);
    }
}

static void Convert(uint32_t stream_rate, uint32_t device_rate, uint32_t channels) {
    Rig r;
    r.hw.rate = device_rate;
    kos_audio_stream_t h = OpenRate(r, stream_rate, channels);
    kos_audio_stream_info_t si;
    std::memset(&si, 0, sizeof si);
    si.struct_size = sizeof si;
    EXPECT(r.s.StreamInfo(h, &si) == KOS_AUDIO_OK && si.format.rate == stream_rate && si.format.channels == channels);
    const std::vector<int16_t> in = Tone(stream_rate * 2, stream_rate, channels);
    WriteBlocks(r, h, in, channels, stream_rate + channels);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    const kos_audio_status_t st = r.Status(h);
    EXPECT(st.state == KOS_AUDIO_STATE_STOPPED && st.underruns == 0 && st.delay_frames == 0 && st.queued_frames == 0);
    EXPECT(Played(st) == stream_rate * 2);
    const std::vector<int16_t> ref = Converted(in, channels, stream_rate, device_rate);
    EXPECT(ref.size() == 2u * device_rate * 2);              // still 2 s: same length, same pitch
    EXPECT(NonSilent(r.hw.played) == ref);
    EXPECT(r.p.now >= 2000 && r.p.now < 2300);
    EXPECT(r.s.Close(h) == KOS_AUDIO_OK && r.p.live.empty() && r.p.bad == 0);
}

// A writer just in time: 100 ms ahead (less than the ring), then about 10 ms of sound every
// 10 ms. The mixer takes the queue down to its last frame again and again:
// what the converter says it can give must be exact, or it counts
// underruns that never happened
static void ConvertJustInTime(uint32_t stream_rate, uint32_t device_rate) {
    Rig r;
    r.hw.rate = device_rate;
    kos_audio_stream_t h = OpenRate(r, stream_rate, 2, 16384);
    const std::vector<int16_t> in = Tone(stream_rate * 2, stream_rate);
    const uint32_t frames = stream_rate * 2;
    uint32_t done = 0, k = 0;
    const uint32_t first = stream_rate / 10;
    EXPECT(r.s.Write(h, in.data(), first, 0) == (int32_t)first);
    done = first;
    while (done < frames) {
        r.p.Advance(10);
        const uint32_t n = std::min<uint32_t>(frames - done, stream_rate / 100 + (k++ % 2 ? 7 : -5));
        EXPECT(r.s.Write(h, in.data() + 2 * done, n, 0) == (int32_t)n);
        done += n;
    }
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    const kos_audio_status_t st = r.Status(h);
    EXPECT(st.underruns == 0 && Played(st) == frames);
    EXPECT(NonSilent(r.hw.played) == Converted(in, 2, stream_rate, device_rate));
    r.s.Close(h);
}

static void test_convert_just_in_time() {
    ConvertJustInTime(44100, 48000);
    ConvertJustInTime(48000, 44100);
}

static void test_convert_44100_to_48000() { Convert(44100, 48000, 2); }
static void test_convert_48000_to_44100() { Convert(48000, 44100, 2); }
static void test_convert_mono() { Convert(44100, 48000, 1); }

// The writer is late: an underrun, then more sound. The converter keeps its
// phase and last frame: the sound goes on as if there was no gap
static void test_convert_across_underrun() {
    Rig r;
    kos_audio_stream_t h = OpenRate(r, 44100);
    const std::vector<int16_t> in = Tone(60000, 44100);
    const std::vector<int16_t> a(in.begin(), in.begin() + 2 * 30001), b(in.begin() + 2 * 30001, in.end());
    WriteBlocks(r, h, a, 2, 7);
    r.p.Advance(1500);                                       // it runs dry
    EXPECT(r.Status(h).underruns == 1);
    WriteBlocks(r, h, b, 2, 9, 30001);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    EXPECT(Played(r.Status(h)) == 60000 && r.Status(h).underruns == 1);
    EXPECT(NonSilent(r.hw.played) == Converted(in, 2, 44100, 48000));
    r.s.Close(h);
}

// Stop drops what was queued, the converter's state too: the next sound
// starts from its own first frame
static void test_convert_stop_starts_afresh() {
    Rig r;
    kos_audio_stream_t h = OpenRate(r, 44100);
    WriteBlocks(r, h, Tone(30000, 44100), 2, 3);
    r.p.Advance(200);
    EXPECT(r.s.Stop(h) == KOS_AUDIO_OK);
    const size_t before = NonSilent(r.hw.played).size();
    const std::vector<int16_t> in = Tone(20000, 44100, 2, 700);
    WriteBlocks(r, h, in, 2, 5, 1u << 30);
    EXPECT(r.s.Drain(h, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    const std::vector<int16_t> all = NonSilent(r.hw.played), ref = Converted(in, 2, 44100, 48000);
    EXPECT(all.size() == before + ref.size());
    EXPECT(std::vector<int16_t>(all.end() - ref.size(), all.end()) == ref);
    r.s.Close(h);
}

// A 44.1 kHz stream joins a 48 kHz one already playing (the join rewinds
// and remixes): the 48 kHz one plays on, the other is converted exactly
static void test_convert_joins_a_playing_stream() {
    Rig r;
    kos_audio_stream_t a = r.OpenOk(2, 96000);
    std::vector<int16_t> ones(2 * 96000, 1);
    EXPECT(r.s.Write(a, ones.data(), 96000, 0) == 96000);    // 2 s of (1, 1)
    r.p.Advance(500);
    kos_audio_stream_t b = OpenRate(r, 44100);
    const std::vector<int16_t> in = Tone(44100, 44100);     // 1 s
    WriteBlocks(r, b, in, 2, 11);
    r.s.Drain(b, 0);
    EXPECT(r.s.Drain(a, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK && r.s.Drain(b, KOS_AUDIO_FOREVER) == KOS_AUDIO_OK);
    size_t only_a = 0;
    std::vector<int16_t> got;
    for (size_t i = 0; i + 1 < r.hw.played.size(); i += 2) {
        const int16_t l = r.hw.played[i], rr = r.hw.played[i + 1];
        if (l == 1 && rr == 1) ++only_a;
        else if (l || rr) { got.push_back((int16_t)(l - 1)); got.push_back((int16_t)(rr - 1)); }
    }
    EXPECT(only_a + got.size() / 2 == 96000);                // a: every frame, once, no gap
    EXPECT(got == Converted(in, 2, 44100, 48000));
    EXPECT(r.Status(a).underruns == 0 && r.Status(b).underruns == 0 && Played(r.Status(b)) == 44100);
    r.s.Close(a);
    r.s.Close(b);
}

static void test_many_streams_late_pump() {
    Rig r;
    r.p.pump_every = 60;
    std::vector<kos_audio_stream_t> hs;
    for (uint32_t k = 0; k < KOS_AUDIO_DEVICE_STREAMS; ++k) {
        r.p.owner = 0x1000 * (k / 4 + 1);
        hs.push_back(r.OpenOk(k % 2 ? 1 : 2));
    }
    std::vector<int16_t> buf(2 * 4096, 1);
    std::vector<uint32_t> sent(hs.size(), 0);
    bool more = true;
    while (more) {
        more = false;
        for (size_t k = 0; k < hs.size(); ++k) {
            if (sent[k] >= 48000) continue;
            r.p.owner = 0x1000 * (k / 4 + 1);
            const int32_t w = r.s.Write(hs[k], buf.data(), std::min<uint32_t>(48000 - sent[k], 4096), 0);
            sent[k] += w > 0 ? w : 0;
            more = true;
        }
        r.p.Advance(2);
    }
    for (size_t k = 0; k < hs.size(); ++k) { r.p.owner = 0x1000 * (k / 4 + 1); r.s.Drain(hs[k], 0); }
    for (size_t k = 0; k < hs.size(); ++k) { r.p.owner = 0x1000 * (k / 4 + 1); EXPECT(r.s.Drain(hs[k], KOS_AUDIO_FOREVER) == KOS_AUDIO_OK); }
    // Every frame is 8 (eight streams of 1), for exactly one second
    size_t eights = 0, other = 0;
    for (size_t i = 0; i + 1 < r.hw.played.size(); i += 2) {
        if (r.hw.played[i] == 8 && r.hw.played[i + 1] == 8) ++eights;
        else if (r.hw.played[i] || r.hw.played[i + 1]) ++other;
    }
    EXPECT(eights == 48000 && other == 0);
    for (size_t k = 0; k < hs.size(); ++k) {
        r.p.owner = 0x1000 * (k / 4 + 1);
        kos_audio_status_t st = r.Status(hs[k]);
        EXPECT(Played(st) == 48000 && st.underruns == 0);
        r.s.Close(hs[k]);
    }
    EXPECT(r.p.live.empty() && r.p.bad == 0);
}

int main() {
    struct { const char* name; void (*fn)(); } tests[] = {
        {"no device", test_no_device},
        {"device info", test_device_info},
        {"open: validation, negotiation, sizes", test_open_validation},
        {"handles, owners and limits", test_handles_and_limits},
        {"write: arguments, partial, non-blocking", test_write_arguments_and_partial},
        {"play and drain 2 s, every frame once", test_play_drain_counter},
        {"a late service thread keeps up", test_late_pump_keeps_up},
        {"mono widened to stereo", test_mono_widened},
        {"start threshold and wait", test_start_threshold_and_wait},
        {"drain: empty, short, timeout, more writes, restart", test_drain_cases},
        {"a write racing the end of a drain is played", test_write_racing_the_end_of_a_drain},
        {"stop silences at once and the stream stays usable", test_stop_silences_at_once},
        {"another thread stops or closes", test_other_thread_stops_or_closes},
        {"underrun counted and recovered", test_underrun_counted_and_recovered},
        {"delay estimate", test_delay_estimate},
        {"process exit closes its streams", test_process_exit},
        {"device errors and no memory", test_device_errors},
        {"status and info arguments", test_status_and_info_arguments},
        {"two streams mixed, every frame of each once", test_two_streams_mixed},
        {"saturation clips the sum", test_saturation},
        {"volume and mute, heard within a period", test_volume_and_mute},
        {"master volume and mute", test_master_volume},
        {"stopping one stream, the other plays on", test_stop_one_other_plays_on},
        {"deferred close invalidates immediately and frees once", test_deferred_close},
        {"a process exits, the other plays on", test_exit_of_one_other_plays_on},
        {"volume of one leaves the other alone", test_volume_of_one_other_untouched},
        {"one drains, the other plays on", test_drain_one_other_plays_on},
        {"a slow client does not block the others", test_slow_client_does_not_block},
        {"a stream joining is heard within a period", test_join_latency},
        {"joining short, then writing on: no hole", test_join_short_then_keep_writing},
        {"a write while mixing a stream behind: no hole", test_write_while_mixing_behind},
        {"44.1 kHz on a 48 kHz device: exact, any block sizes", test_convert_44100_to_48000},
        {"48 kHz on a 44.1 kHz device: exact, any block sizes", test_convert_48000_to_44100},
        {"mono 44.1 kHz widened and converted", test_convert_mono},
        {"converting across an underrun: the phase goes on", test_convert_across_underrun},
        {"converting for a writer just in time: no false underrun", test_convert_just_in_time},
        {"stop, then a new sound converted afresh", test_convert_stop_starts_afresh},
        {"a 44.1 kHz stream joins a 48 kHz one", test_convert_joins_a_playing_stream},
        {"eight streams with a late pump", test_many_streams_late_pump},
    };
    int run = 0;
    for (auto& t : tests) {
        const int before = g_failed;
        ++run;
        t.fn();
        std::printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
    }
    if (g_failed) { std::printf("audio service: %d expectation(s) failed\n", g_failed); return 1; }
    std::printf("audio service: all %d tests passed\n", run);
    return 0;
}
