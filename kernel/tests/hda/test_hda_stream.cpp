// Host tests of the HDA output stream (hda_stream.cpp) against a simulated
// DMA engine that plays 48 kHz from the BDL in host memory, records every
// sample it sends to the codec and catches reads of freed pages.
//
// The writer sends a counter: frame n has left sample n (1..32767, then
// again from 1) and right sample -n. Silence is 0. So the non-silent samples
// the engine played must be exactly 1, 2, 3, ... with nothing repeated
// (stale data) or missing.
//
//   cmake --build <build> --target hda_tests

#include "fake_hda.hpp"

namespace {

struct StreamRig {
    FakeController h;
    FakeDma dma;
    FakeLock lock;
    OutputStream s;
    StreamConfig cfg{4, 1, 0x0011, 4};     // first output descriptor of a 4-in controller
    uint32_t next = 1;                      // writer's next sample value
    std::uint64_t handed = 0;                    // frames the stream accepted

    StreamRig() { h.dma_pages = &dma; h.stream_sd = SdOffset(4); }
    bool Open() { return s.Open(h, dma, lock, cfg); }
    void Run(uint32_t us, bool irqs = true) { h.Run(us, [&] { s.HandleInterrupt(); }, irqs); }

    // Write up to `max` frames of the counter signal; returns frames accepted
    uint32_t Feed(uint32_t max) {
        std::vector<int16_t> buf;
        uint32_t v = next;
        for (uint32_t i = 0; i < max; ++i) {
            buf.push_back((int16_t)v); buf.push_back((int16_t)-(int32_t)v);
            v = v == 32767 ? 1 : v + 1;
        }
        const uint32_t n = s.Write(buf.data(), max);
        for (uint32_t i = 0; i < n; ++i) next = next == 32767 ? 1 : next + 1;
        handed += n;
        return n;
    }

    // Play `total` frames, polling every `step_us`
    void PlayAll(std::uint64_t total, uint32_t step_us = 2000, bool irqs = true) {
        while (handed < total) {
            const std::uint64_t want = total - handed;
            Feed(want > 100000 ? 100000 : (uint32_t)want);
            if (handed < total) Run(step_us, irqs);
        }
    }
    bool DrainFor(uint32_t max_us, bool irqs = true) {
        s.EndOfData();
        for (uint32_t t = 0; t < max_us; t += 1000) {
            if (s.Drained()) return true;
            Run(1000, irqs);
        }
        return s.Drained();
    }
};

// Non-silent left samples played must be 1, 2, 3, ... (count of them in *n)
bool CounterIntact(const std::vector<int16_t>& played, std::uint64_t* n) {
    uint32_t expect = 1;
    *n = 0;
    for (size_t i = 0; i + 1 < played.size(); i += 2) {
        const int16_t l = played[i], r = played[i + 1];
        if (l == 0 && r == 0) continue;
        if (l != (int16_t)expect || r != (int16_t)-(int32_t)expect) {
            std::printf("    sample %zu: got %d/%d, expected %u\n", i / 2, l, r, expect);
            return false;
        }
        expect = expect == 32767 ? 1 : expect + 1;
        ++*n;
    }
    return true;
}

} // namespace

static void test_open_programs_descriptor() {
    StreamRig r;
    EXPECT(r.Open());
    EXPECT(r.s.State() == StreamState::Ready && r.s.RingFrames() == 4 * 1024);
    EXPECT(r.dma.allocs == 5);                               // BDL + 4 periods
    const uint32_t sd = SdOffset(4);
    EXPECT(r.h.Reg32(sd + SD_CBL) == 4 * 4096);
    EXPECT(r.h.Reg16(sd + SD_LVI) == 3);
    EXPECT(r.h.Reg16(sd + SD_FMT) == 0x0011);
    EXPECT((r.h.Reg8(sd + SD_CTL2) >> 4) == 1);              // stream tag
    EXPECT((r.h.Reg8(sd + SD_CTL) & (SDCTL_RUN | SDCTL_SRST)) == 0);
    // BDL: four 4 KiB entries with IOC, pages cleared (the allocator fills 0xA5)
    const uint32_t bdl = r.h.Reg32(sd + SD_BDPL);
    EXPECT(bdl % 128 == 0);
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t e[4];
        r.dma.Read(bdl + i * 16, e, 16, &v);
        EXPECT(e[0] % 128 == 0 && e[1] == 0 && e[2] == 4096 && e[3] == BDL_IOC);
        uint8_t b[16];
        r.dma.Read(e[0] + 100, b, 16, &v);
        for (uint8_t x : b) EXPECT(x == 0);
    }
    EXPECT(v == 0);
    EXPECT(r.s.FreeFrames() == 4 * 1024);                    // the whole ring for prefill
}

static void test_tone_over_many_wraps() {
    StreamRig r;
    EXPECT(r.Open());
    r.Feed(4096);                                            // prefill
    EXPECT(r.s.FreeFrames() == 0);
    EXPECT(r.s.Start());
    r.PlayAll(48000);                                        // one second: ~11 laps of the ring
    EXPECT(r.DrainFor(200000));
    const StreamStats st = r.s.Stats();
    EXPECT(st.underruns == 0 && st.fifo_errors == 0 && st.desc_errors == 0);
    EXPECT(st.wraps >= 11);
    EXPECT(st.irqs >= 48000 / 1024);                         // one per period
    EXPECT(r.s.Stop() == StopResult::Stopped);
    EXPECT(r.s.Close() == StopResult::Stopped);
    std::uint64_t n;
    EXPECT(CounterIntact(r.h.played, &n) && n == 48000);     // every sample, in order, once
    EXPECT(r.h.dma_violations == 0 && r.dma.Live() == 0 && r.dma.frees == 5 && r.dma.bad_frees == 0);
}

static void test_underrun_plays_silence_and_recovers() {
    StreamRig r;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.PlayAll(12000);
    r.Run(150000);                                           // writer stalls 150 ms: the ring runs dry
    const uint32_t after_gap = r.s.Stats().underruns;
    EXPECT(after_gap == 1);                                  // one gap, one underrun
    EXPECT(r.s.Stats().first_underrun >= 12000 && r.s.Stats().first_underrun < 12000 + 4096 + 100);
    r.PlayAll(24000);                                        // the writer is back
    EXPECT(r.s.Stats().underruns == after_gap);              // recovered: no new underruns
    EXPECT(r.s.Stats().skipped_frames >= 150000 * 48 / 1000 - 4096 - 1024);
    r.Run(120000);                                           // a second gap is a second underrun
    EXPECT(r.s.Stats().underruns == 2);
    r.PlayAll(36000);
    EXPECT(r.DrainFor(200000));
    EXPECT(r.s.Stats().underruns == 2);
    EXPECT(r.s.Stats().written_frames == 36000);             // only what the writer handed over
    r.s.Close();
    std::uint64_t n;
    EXPECT(CounterIntact(r.h.played, &n) && n == 36000);     // silence in the gap, never stale data
    // And the gap was silence: the stall outlasted the ring (150 ms > 85 ms)
    size_t first = 0, last = 0, zeros = 0;
    for (size_t i = 0; i + 1 < r.h.played.size(); i += 2) if (r.h.played[i]) { if (!first) first = i; last = i; }
    for (size_t i = first; i < last; i += 2) if (!r.h.played[i]) ++zeros;
    EXPECT(zeros >= 2 * 2500);
    EXPECT(r.h.dma_violations == 0);
}

// The controller fetches fifo_bytes ahead of LPIB: a writer that is late by
// less than that has already lost those frames. The stream must see the
// underrun and resume past the FIFO, not at LPIB or at LPIB's next period.
static void test_late_write_inside_fifo() {
    StreamRig r;                                             // FIFO: 256 bytes = 64 frames
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    while (r.h.frames_consumed < 4096 - 32) {                // 32 frames left; the FIFO is past the end
        r.Run(1, false);
        if (r.h.frames_consumed % 512 == 0) r.s.Poll();      // the IRQ's work, without writing
    }
    r.PlayAll(4096 + 8000, 2000, false);
    EXPECT(r.DrainFor(200000, false));
    EXPECT(r.s.Stats().underruns == 1);                      // the gap is seen ...
    r.s.Close();
    std::uint64_t n;
    EXPECT(CounterIntact(r.h.played, &n) && n == 4096 + 8000);   // ... and no sample was lost in it
}

static void test_missed_interrupts() {
    StreamRig r;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.PlayAll(24000, 2000, false);                           // no IRQ delivered: the writer's polls suffice
    EXPECT(r.DrainFor(200000, false));
    EXPECT(r.s.Stats().underruns == 0 && r.s.Stats().irqs == 0);
    r.s.Close();
    std::uint64_t n;
    EXPECT(CounterIntact(r.h.played, &n) && n == 24000);
}

static void test_writer_never_overwrites_unplayed() {
    StreamRig r;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.Run(10000);                                            // 480 frames: inside the first period
    EXPECT(r.s.FreeFrames() == 0);                           // nothing finished yet
    EXPECT(r.Feed(100) == 0);
    r.Run(12000);                                            // past the first period (1024 frames)
    EXPECT(r.s.FreeFrames() == 1024);                        // exactly that period, cleared
    EXPECT(r.s.QueuedFrames() < 4096 && r.s.QueuedFrames() > 2048);
    r.s.Close();
}

static void test_stop_then_no_dma_and_freed() {
    StreamRig r;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.PlayAll(20000);
    EXPECT(r.s.Stop() == StopResult::Stopped);
    const uint32_t consumed = r.h.frames_consumed;
    EXPECT(r.s.Close() == StopResult::Stopped);
    EXPECT(r.dma.Live() == 0 && r.dma.frees == 5);
    r.Run(100000);                                           // the engine is stopped: it reads nothing
    EXPECT(r.h.frames_consumed == consumed && r.h.dma_violations == 0);
    EXPECT(r.Feed(10) == 0 && r.s.State() == StreamState::Closed);
    EXPECT((r.h.Reg32(INTCTL) & (1u << 4)) == 0);            // stream interrupt disabled
}

static void test_stop_needs_reset() {
    StreamRig r;
    r.h.run_ignores_clear = true;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.Run(30000);
    const uint32_t t0 = r.h.now;
    EXPECT(r.s.Stop() == StopResult::StoppedByReset);
    EXPECT(r.h.now - t0 < kStreamStopTimeoutUs + 3 * kStreamResetTimeoutUs + 1000);
    r.s.Close();
    const uint32_t consumed = r.h.frames_consumed;
    r.Run(50000);
    EXPECT(r.h.frames_consumed == consumed && r.h.dma_violations == 0 && r.dma.Live() == 0);
}

static void test_unstoppable_engine_keeps_memory() {
    StreamRig r;
    r.h.run_stuck_hard = true;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.Run(30000);
    EXPECT(r.s.Stop() == StopResult::NotStopped);
    EXPECT(r.s.Close() == StopResult::NotStopped && r.s.Quarantined());
    EXPECT(r.dma.frees == 0 && r.dma.Live() == 5);           // never freed under a running engine
    r.Run(100000);                                           // it keeps reading: only live memory
    EXPECT(r.h.dma_violations == 0);
}

static void test_descriptor_error() {
    StreamRig r;
    r.h.dese_after_frames = 3000;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.Run(100000);
    EXPECT(r.s.State() == StreamState::Error && r.s.Stats().desc_errors == 1);
    EXPECT((r.h.Reg8(SdOffset(4) + SD_CTL) & SDCTL_RUN) == 0);
    EXPECT(r.Feed(100) == 0);
    EXPECT(r.s.Close() == StopResult::Stopped && r.dma.Live() == 0);
}

static void test_fifo_error_counted() {
    StreamRig r;
    r.h.fifoe_after_frames = 2000;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.PlayAll(10000);
    EXPECT(r.s.Stats().fifo_errors == 1 && r.s.State() == StreamState::Running);
    r.s.Close();
}

static void test_open_failures_release_everything() {
    for (uint32_t k = 0; k < 5; ++k) {                       // the k-th allocation fails
        StreamRig r;
        r.dma.fail_after = k;
        EXPECT(!r.Open());
        EXPECT(r.dma.Live() == 0 && r.dma.bad_frees == 0 && r.s.State() == StreamState::Closed);
    }
    StreamRig s;
    s.h.srst_stuck = true;                                   // the descriptor never comes out of reset
    EXPECT(!s.Open() && s.dma.Live() == 0);
    StreamRig b;
    b.cfg.periods = 1;
    EXPECT(!b.Open());
    b.cfg.periods = 4; b.cfg.tag = 0;
    EXPECT(!b.Open());
    b.cfg.tag = 16;
    EXPECT(!b.Open() && b.dma.allocs == 0);
}

static void test_end_of_data_is_not_underrun() {
    StreamRig r;
    EXPECT(r.Open());
    r.Feed(1500);                                            // a short sound, less than the ring
    r.s.Start();
    EXPECT(r.DrainFor(200000));
    EXPECT(r.s.UnplayedFrames() == 0);
    r.Run(100000);                                           // keeps running on silence
    EXPECT(r.s.Stats().underruns == 0);
    EXPECT(r.Feed(1000) == 1000);                            // more data after the end plays on ...
    EXPECT(r.s.UnplayedFrames() == 1000);
    EXPECT(r.DrainFor(200000));
    EXPECT(r.s.Stats().underruns == 0);                      // ... and is not an underrun either
    r.s.Close();
    std::uint64_t n;
    EXPECT(CounterIntact(r.h.played, &n) && n == 2500);
}

// UnplayedFrames counts written data only, never the silence of a gap
static void test_unplayed_frames() {
    StreamRig r;
    EXPECT(r.Open());
    EXPECT(r.Feed(4096) == 4096 && r.s.UnplayedFrames() == 4096);
    r.s.Start();
    r.Run(20000);                                            // ~960 frames
    const uint32_t u = r.s.UnplayedFrames();
    EXPECT(u < 4096 - 900 && u > 4096 - 1100);
    r.Run(150000);                                           // runs dry: a gap
    EXPECT(r.s.Stats().underruns == 1 && r.s.UnplayedFrames() == 0);
    EXPECT(r.Feed(500) == 500 && r.s.UnplayedFrames() == 500);   // the gap's silence is not counted
    r.s.Close();
}

// Rewind takes back unfetched data (cleared to silence) and the next writes
// replace it: what plays is still every frame once, in order
static void test_rewind_rewrites_unfetched_data() {
    StreamRig r;
    EXPECT(r.Open());
    EXPECT(r.Feed(4096) == 4096);
    EXPECT(r.s.Rewind(0, 100) == 100);                       // not running: anything goes
    EXPECT(r.s.UnplayedFrames() == 3996);
    r.next = 3997; r.handed = 3996;
    r.s.Start();
    r.Run(20000);                                            // ~960 played, the FIFO 64 ahead
    const uint32_t before = r.s.UnplayedFrames();
    const uint32_t back = r.s.Rewind(256, 0xFFFFFFFFu);
    // Kept: the FIFO (64 frames) and 256 more past LPIB
    EXPECT(back > 0 && before - back >= 256 + 64 && before - back <= 256 + 64 + 64);
    EXPECT(r.s.UnplayedFrames() == before - back);
    EXPECT(r.s.Rewind(256, 0xFFFFFFFFu) == 0);               // nothing more to take
    EXPECT(r.s.Rewind(0, 10) == 10);                         // max_frames is a limit
    r.next = (uint32_t)(r.handed - back - 10 + 1);           // write those frames again
    r.handed -= back + 10;
    r.PlayAll(12000);
    EXPECT(r.DrainFor(200000));
    EXPECT(r.s.Stats().underruns == 0);
    r.s.Close();
    std::uint64_t n;
    EXPECT(CounterIntact(r.h.played, &n) && n == 12000);
    EXPECT(r.h.dma_violations == 0);
}

// After a gap, data before the gap is never taken back
static void test_rewind_stops_at_a_gap() {
    StreamRig r;
    EXPECT(r.Open());
    r.Feed(4096);
    r.s.Start();
    r.Run(150000);                                           // dry: a gap
    EXPECT(r.s.Stats().underruns == 1);
    EXPECT(r.s.Rewind(0, 0xFFFFFFFFu) == 0);
    EXPECT(r.Feed(500) == 500);
    EXPECT(r.s.Rewind(0, 0xFFFFFFFFu) == 500);               // the new data only
    EXPECT(r.s.UnplayedFrames() == 0);
    r.s.Close();
}

static void test_irq_uses_lock_and_ignores_others() {
    StreamRig r;
    EXPECT(r.Open());
    EXPECT(!r.s.HandleInterrupt());                          // nothing pending: not ours
    r.Feed(4096);
    r.s.Start();
    const uint32_t locks = r.lock.locks;
    r.Run(30000);
    EXPECT(r.s.Stats().irqs >= 1 && r.lock.locks > locks && r.lock.max_depth == 1 && r.lock.depth == 0);
    r.s.Close();
}

int main() {
    struct { const char* name; void (*fn)(); } tests[] = {
        {"open programs the descriptor", test_open_programs_descriptor},
        {"tone over many wraps", test_tone_over_many_wraps},
        {"underrun plays silence and recovers", test_underrun_plays_silence_and_recovers},
        {"late write inside the FIFO", test_late_write_inside_fifo},
        {"missed interrupts", test_missed_interrupts},
        {"writer never overwrites unplayed data", test_writer_never_overwrites_unplayed},
        {"stop: no DMA after, memory freed", test_stop_then_no_dma_and_freed},
        {"stop needs a stream reset", test_stop_needs_reset},
        {"unstoppable engine keeps its memory", test_unstoppable_engine_keeps_memory},
        {"descriptor error", test_descriptor_error},
        {"FIFO error counted", test_fifo_error_counted},
        {"open failures release everything", test_open_failures_release_everything},
        {"end of data is not an underrun", test_end_of_data_is_not_underrun},
        {"unplayed frames", test_unplayed_frames},
        {"IRQ takes the lock, ignores others", test_irq_uses_lock_and_ignores_others},
        {"rewind rewrites unfetched data", test_rewind_rewrites_unfetched_data},
        {"rewind stops at a gap", test_rewind_stops_at_a_gap},
    };
    int run = 0;
    for (auto& t : tests) {
        const int before = g_failed;
        ++run;
        t.fn();
        std::printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
    }
    if (g_failed) { std::printf("hda stream: %d expectation(s) failed\n", g_failed); return 1; }
    std::printf("hda stream: all %d tests passed\n", run);
    return 0;
}
