// Host tests of the HDA controller reset (src/drivers/audio/hda/hda_controller.cpp)
// against a simulated controller: the normal path, and failures QEMU cannot
// produce (a controller stuck in or out of reset, a DMA engine that keeps
// running, no device at all). Time is simulated, so the tests check that
// every wait ends within its timeout instead of hanging.
//
//   cmake --build <build> --target hda_tests

#include <drivers/audio/hda/hda_controller.hpp>

#include <cstdio>
#include <cstring>

using namespace kos::drivers::audio::hda;

static int g_failed = 0, g_run = 0;
#define EXPECT(c) do { if (!(c)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_failed; } } while (0)

// A controller as the specification describes it, with switches to break it.
class FakeHda final : public RegisterIo {
public:
    // Behaviour
    bool     absent = false;         // nothing answers: every read is all ones
    bool     stuck_in_reset = false; // CRST never goes back to 1
    bool     stuck_out_of_reset = false; // CRST never goes to 0
    int      stuck_stream = -1;      // this stream's RUN bit cannot be cleared
    bool     stuck_corb = false;     // CORB keeps running
    uint16_t codecs = 0x0001;        // codecs that report in after reset
    uint32_t enter_delay_us = 30;    // time the controller takes to change CRST
    uint32_t leave_delay_us = 40;
    uint16_t gcap = 0x4401;          // 4 out, 4 in, 0 bidir, 64-bit (as QEMU)

    // Observations
    uint32_t now = 0;                // simulated microseconds
    uint32_t reads = 0, writes = 0;
    uint32_t crst_writes_to_0 = 0, crst_writes_to_1 = 0;
    uint32_t entered_reset_at = 0;   // when CRST last read 0
    uint32_t held_in_reset_us = 0;   // from then to the write of CRST=1

    FakeHda() { std::memset(regs_, 0, sizeof regs_); Power(); }

    void Power() {
        Put16(GCAP, gcap);
        regs_[VMIN] = 0; regs_[VMAJ] = 1;
        Put16(OUTPAY, 0x3C); Put16(INPAY, 0x1D);
        Put32(GCTL, GCTL_CRST);          // out of reset, as firmware leaves it
    }

    uint32_t StreamCountFake() const { return GcapOss(gcap) + GcapIss(gcap) + GcapBss(gcap); }

    // Firmware or an earlier user left things running
    void StartEverything() {
        regs_[CORBCTL] = CORBCTL_RUN;
        regs_[RIRBCTL] = RIRBCTL_DMAEN;
        for (uint32_t i = 0; i < StreamCountFake(); ++i) regs_[SdOffset(i)] = SDCTL_RUN;
        Put32(INTCTL, 0xC00000FFu);
        Put16(WAKEEN, 0x7);
    }

    uint8_t Get8(uint32_t o) const { return regs_[o]; }
    uint16_t Get16(uint32_t o) const { return (uint16_t)(regs_[o] | regs_[o + 1] << 8); }
    uint32_t Get32(uint32_t o) const { return (uint32_t)Get16(o) | (uint32_t)Get16(o + 2) << 16; }

    // RegisterIo
    uint8_t Read8(uint32_t o) override { Tick(); ++reads; return absent ? 0xFF : regs_[o]; }
    uint16_t Read16(uint32_t o) override { Tick(); ++reads; return absent ? 0xFFFF : Get16(o); }
    uint32_t Read32(uint32_t o) override { Tick(); ++reads; return absent ? 0xFFFFFFFFu : Get32(o); }
    void Write8(uint32_t o, uint8_t v) override { Tick(); ++writes; if (!absent) Store8(o, v); }
    void Write16(uint32_t o, uint16_t v) override {
        Tick(); ++writes;
        if (absent) return;
        if (o == STATESTS) { Put16(STATESTS, (uint16_t)(Get16(STATESTS) & ~v)); return; }   // write 1 to clear
        Put16(o, v);
    }
    void Write32(uint32_t o, uint32_t v) override {
        Tick(); ++writes;
        if (absent) return;
        if (o == GCTL) { WriteGctl(v); return; }
        Put32(o, v);
    }
    uint32_t NowUs() override { Tick(); return now; }
    // Let simulated time pass without the code under test doing anything
    void Advance(uint32_t us) { while (us--) Tick(); }

private:
    uint8_t regs_[kMmioSize];
    // CRST change in progress: becomes `target` at `at`
    bool pending_ = false;
    bool target_ = false;
    uint32_t at_ = 0;

    void Put16(uint32_t o, uint16_t v) { regs_[o] = (uint8_t)v; regs_[o + 1] = (uint8_t)(v >> 8); }
    void Put32(uint32_t o, uint32_t v) { Put16(o, (uint16_t)v); Put16(o + 2, (uint16_t)(v >> 16)); }

    void Store8(uint32_t o, uint8_t v) {
        if (o == CORBCTL && stuck_corb) v |= CORBCTL_RUN;
        for (uint32_t i = 0; i < StreamCountFake(); ++i) {
            if (o == SdOffset(i) + SD_STS) { regs_[o] = (uint8_t)(regs_[o] & ~v); return; }  // write 1 to clear
            if (o == SdOffset(i) + SD_CTL && (int)i == stuck_stream) v |= SDCTL_RUN;
        }
        regs_[o] = v;
    }

    void WriteGctl(uint32_t v) {
        const bool want = (v & GCTL_CRST) != 0;
        if (want) { ++crst_writes_to_1; held_in_reset_us = now - entered_reset_at; } else ++crst_writes_to_0;
        Put32(GCTL, (Get32(GCTL) & GCTL_CRST) | (v & ~GCTL_CRST));   // CRST changes later
        if (want && stuck_in_reset) return;
        if (!want && stuck_out_of_reset) return;
        pending_ = true;
        target_ = want;
        at_ = now + (want ? leave_delay_us : enter_delay_us);
    }

    void Tick() {
        ++now;                                  // every access costs a microsecond
        if (pending_ && (kos::common::int32_t)(now - at_) >= 0) {
            pending_ = false;
            if (target_) {
                Put32(GCTL, Get32(GCTL) | GCTL_CRST);
                Put16(STATESTS, codecs);        // codecs report in
            } else {
                // In reset every register except GCTL and STATESTS reads as at power-up
                entered_reset_at = now;
                const uint32_t gctl = Get32(GCTL) & ~GCTL_CRST;
                std::memset(regs_, 0, sizeof regs_);
                Power();
                Put32(GCTL, gctl);
            }
        }
    }
};

static void ExpectSafe(FakeHda& h) {
    EXPECT((h.Get32(GCTL) & GCTL_CRST) == 0);  // held in reset
    EXPECT(h.Get32(INTCTL) == 0);              // no interrupts
    EXPECT(h.Get16(WAKEEN) == 0);
}

static void ExpectDmaStopped(FakeHda& h) {
    EXPECT((h.Get8(CORBCTL) & CORBCTL_RUN) == 0);
    EXPECT((h.Get8(RIRBCTL) & RIRBCTL_DMAEN) == 0);
    for (uint32_t i = 0; i < h.StreamCountFake(); ++i) EXPECT((h.Get8(SdOffset(i)) & SDCTL_RUN) == 0);
}

static void test_capabilities() {
    FakeHda h;
    h.gcap = 0x4401; h.Power();
    Capabilities c = ReadCapabilities(h);
    EXPECT(c.version_major == 1 && c.version_minor == 0);
    EXPECT(c.output_streams == 4 && c.input_streams == 4 && c.bidir_streams == 0);
    EXPECT(c.sdo_lines == 1 && c.addr64);
    EXPECT(c.output_payload == 0x3C && c.input_payload == 0x1D);
    EXPECT(h.writes == 0);                     // reading changes nothing

    FakeHda g;
    g.gcap = (uint16_t)(3u << 12 | 5u << 8 | 2u << 3 | 2u << 1); g.Power();
    c = ReadCapabilities(g);
    EXPECT(c.output_streams == 3 && c.input_streams == 5 && c.bidir_streams == 2);
    EXPECT(c.sdo_lines == 4 && !c.addr64 && c.StreamCount() == 10);
}

static void test_normal_reset() {
    FakeHda h;
    const Capabilities c = ReadCapabilities(h);
    const ResetReport r = Reset(h, c);
    EXPECT(r.result == ResetResult::Ok);
    EXPECT(r.codec_mask == 0x0001);
    EXPECT(h.Get16(STATESTS) == 0);            // reported codecs cleared
    EXPECT((h.Get32(GCTL) & GCTL_CRST) != 0);  // out of reset
    EXPECT(h.Get32(INTCTL) == 0);
    EXPECT(h.crst_writes_to_0 == 1 && h.crst_writes_to_1 == 1);
    EXPECT(r.enter_us >= 30 && r.enter_us < 100);
    EXPECT(r.leave_us >= 40 && r.leave_us < 100);
    // CRST held at least 100 us; codecs given at least 521 us
    EXPECT(h.held_in_reset_us >= kResetHoldUs);
    EXPECT(r.total_us >= kResetHoldUs + kCodecWakeUs);
    EXPECT(r.total_us < 5000);
}

static void test_reset_stops_running_dma() {
    FakeHda h;
    h.StartEverything();
    const Capabilities c = ReadCapabilities(h);
    const ResetReport r = Reset(h, c);
    EXPECT(r.result == ResetResult::Ok);
    ExpectDmaStopped(h);
    EXPECT(h.Get32(INTCTL) == 0);
}

static void test_several_codecs() {
    FakeHda h;
    h.codecs = 0x0005;                         // codecs at addresses 0 and 2
    const ResetReport r = Reset(h, ReadCapabilities(h));
    EXPECT(r.result == ResetResult::Ok && r.codec_mask == 0x0005);

    FakeHda n;
    n.codecs = 0;                              // controller without codecs
    const ResetReport q = Reset(n, ReadCapabilities(n));
    EXPECT(q.result == ResetResult::Ok && q.codec_mask == 0);
}

static void test_stuck_in_reset_times_out() {
    FakeHda h;
    h.stuck_in_reset = true;
    const ResetReport r = Reset(h, ReadCapabilities(h));
    EXPECT(r.result == ResetResult::LeaveResetTimeout);
    EXPECT(r.leave_us == kLeaveResetTimeoutUs + 1);
    EXPECT(r.total_us > kLeaveResetTimeoutUs && r.total_us < kLeaveResetTimeoutUs + 10000);
    ExpectSafe(h);
}

static void test_never_enters_reset_times_out() {
    FakeHda h;
    h.stuck_out_of_reset = true;
    const ResetReport r = Reset(h, ReadCapabilities(h));
    EXPECT(r.result == ResetResult::EnterResetTimeout);
    EXPECT(r.total_us > kEnterResetTimeoutUs && r.total_us < kEnterResetTimeoutUs + 10000);
    EXPECT(h.crst_writes_to_1 == 0);           // never tried to leave a reset it did not enter
    EXPECT(h.Get32(INTCTL) == 0);
}

static void test_slow_but_within_timeout() {
    FakeHda h;
    h.enter_delay_us = 90000;                  // 90 ms: slow, still inside 100 ms
    h.leave_delay_us = 90000;
    const ResetReport r = Reset(h, ReadCapabilities(h));
    EXPECT(r.result == ResetResult::Ok);
    EXPECT(r.enter_us >= 90000 && r.leave_us >= 90000);
}

static void test_stuck_stream_dma_times_out() {
    FakeHda h;
    h.StartEverything();
    h.stuck_stream = 5;                        // an output stream that will not stop
    const ResetReport r = Reset(h, ReadCapabilities(h));
    EXPECT(r.result == ResetResult::StopDmaTimeout);
    EXPECT(r.total_us > kStopDmaTimeoutUs && r.total_us < kStopDmaTimeoutUs + 10000);
    EXPECT(h.crst_writes_to_0 == 1);           // MakeSafe still put it in reset
    EXPECT(h.Get32(INTCTL) == 0);

    FakeHda g;
    g.StartEverything();
    g.stuck_corb = true;
    EXPECT(Reset(g, ReadCapabilities(g)).result == ResetResult::StopDmaTimeout);
}

static void test_absent_device() {
    FakeHda h;
    h.absent = true;                           // reads all ones
    const Capabilities c = ReadCapabilities(h);
    EXPECT(c.version_major == 0xFF);
    const uint32_t before = h.now;
    const ResetReport r = Reset(h, c);
    EXPECT(r.result == ResetResult::BadVersion);
    EXPECT(h.now - before < 1000);             // no waiting at all
}

static void test_clock_wraps() {
    FakeHda h;
    h.now = 0xFFFFFF00u;                       // 32-bit microsecond clock about to wrap
    ResetReport r = Reset(h, ReadCapabilities(h));
    EXPECT(r.result == ResetResult::Ok);
    EXPECT(r.total_us < 5000);

    FakeHda g;
    g.now = 0xFFFFFF00u;
    g.stuck_in_reset = true;
    r = Reset(g, ReadCapabilities(g));
    EXPECT(r.result == ResetResult::LeaveResetTimeout);
    EXPECT(r.total_us < kLeaveResetTimeoutUs + 10000);
}

static void test_reset_twice() {
    FakeHda h;
    const Capabilities c = ReadCapabilities(h);
    EXPECT(Reset(h, c).result == ResetResult::Ok);
    const ResetReport r = Reset(h, c);         // a second reset works the same
    EXPECT(r.result == ResetResult::Ok && r.codec_mask == 0x0001);
}

static void test_make_safe() {
    FakeHda h;
    h.StartEverything();
    const Capabilities c = ReadCapabilities(h);
    const uint32_t before = h.now;
    MakeSafe(h, c);
    EXPECT(h.now - before < 1000);             // never waits
    h.Advance(1000);                           // the controller then enters reset
    ExpectSafe(h);
    ExpectDmaStopped(h);
}

static void test_result_names() {
    EXPECT(std::strcmp(ResultName(ResetResult::Ok), "ok") == 0);
    EXPECT(std::strlen(ResultName(ResetResult::LeaveResetTimeout)) > 0);
}

int main() {
    struct { const char* name; void (*fn)(); } tests[] = {
        {"capabilities", test_capabilities},
        {"normal reset", test_normal_reset},
        {"reset stops running DMA", test_reset_stops_running_dma},
        {"several codecs / none", test_several_codecs},
        {"stuck in reset times out", test_stuck_in_reset_times_out},
        {"never enters reset times out", test_never_enters_reset_times_out},
        {"slow controller within timeout", test_slow_but_within_timeout},
        {"stuck DMA times out", test_stuck_stream_dma_times_out},
        {"absent device", test_absent_device},
        {"clock wrap", test_clock_wraps},
        {"reset twice", test_reset_twice},
        {"make safe", test_make_safe},
        {"result names", test_result_names},
    };
    for (auto& t : tests) {
        const int before = g_failed;
        ++g_run;
        t.fn();
        std::printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
    }
    if (g_failed) { std::printf("hda reset: %d expectation(s) failed\n", g_failed); return 1; }
    std::printf("hda reset: all %d tests passed\n", g_run);
    return 0;
}
