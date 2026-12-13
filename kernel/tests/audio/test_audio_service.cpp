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
#include <cstring>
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
        d->rate = rate; d->period_frames = 1024; d->name = "Fake HDA analog out";
        return true;
    }
    bool Open() override {
        if (fail_open || open) return false;
        open = true; started = eod = starving = false; fifo.clear(); underruns = 0; ++opens;
        return true;
    }
    uint32_t Free() override { return open ? capacity - (uint32_t)fifo.size() / 2 : 0; }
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
    uint32_t Underruns() override { return underruns; }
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
    EXPECT(di.formats == KOS_AUDIO_FORMAT_BIT(KOS_AUDIO_FORMAT_S16LE) && di.rates == KOS_AUDIO_RATE_48000);
    EXPECT(di.channels_max == 2 && di.preferred.sample_format == 1 && di.preferred.channels == 2 && di.preferred.rate == 48000);
    EXPECT(!di.reserved[0] && !di.reserved[1] && !di.reserved[2] && !di.reserved[3]);
    EXPECT(std::strcmp(di.name, "Fake HDA analog out") == 0);
    Rig q;
    q.hw.rate = 44100;
    EXPECT(q.s.DeviceInfo(0, &di) == KOS_AUDIO_OK && di.rates == KOS_AUDIO_RATE_44100 && di.preferred.rate == 44100);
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
    d = r.Desc(); d.abi_version = 2;          EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.flags = 1;                EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.device = 2;               EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNAVAILABLE);
    d = r.Desc(); d.format.sample_format = 2; EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.format.channels = 3;      EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
    d = r.Desc(); d.format.rate = 44100;      EXPECT(r.s.Open(&d, &h) == KOS_AUDIO_E_UNSUPPORTED);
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
    EXPECT(r.p.live.begin()->second == KOS_AUDIO_BUFFER_MIN * 2);   // mono queue: 2 bytes a frame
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
    EXPECT(r.s.Open(&d, &b) == KOS_AUDIO_E_LIMIT && b == 0);   // one stream on the device for now
    EXPECT(r.p.live.size() == 1);                            // the refused open left nothing

    // Another process may not use the handle
    r.p.owner = 0x2000;
    kos_audio_status_t st;
    std::memset(&st, 0, sizeof st);
    st.struct_size = sizeof st;
    int16_t fr[4] = {1, 2, 3, 4};
    EXPECT(r.s.Write(a, fr, 1, 0) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Status(a, &st) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Wait(a, 1, 0) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Drain(a, 0) == KOS_AUDIO_E_HANDLE);
    EXPECT(r.s.Stop(a) == KOS_AUDIO_E_HANDLE);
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
