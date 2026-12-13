// Host tests of the HDA command transports (hda_command.cpp) and codec
// enumeration (hda_codec.cpp), against a simulated controller that runs the
// CORB/RIRB by "DMA" into host memory and a simulated codec. Faults QEMU
// cannot produce are injected: codecs that never answer or stop answering,
// late responses, unsolicited responses, responses from another codec,
// nonsense topologies, rings that do not reset or start.
//
//   cmake --build <build> --target hda_tests

#include <drivers/audio/hda/hda_codec.hpp>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <map>
#include <deque>

using namespace kos::drivers::audio::hda;
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;

static int g_failed = 0;
#define EXPECT(c) do { if (!(c)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_failed; } } while (0)

// ---------------------------------------------------------------- codec model

struct FakeNode {
    std::map<uint32_t, uint32_t> params;   // GET_PARAMETER id -> value
    uint32_t config = 0, pin_ctl = 0, conn_select = 0, power = 0;
    std::vector<uint32_t> conn_entries;    // raw entries (range bit included)
    bool long_form = false;
};

struct FakeCodec {
    std::map<uint32_t, FakeNode> nodes;

    uint32_t Answer(uint32_t cmd) const {
        const uint32_t nid = (cmd >> 20) & 0xFF, v = (cmd >> 8) & 0xFFF, pl = cmd & 0xFF;
        auto it = nodes.find(nid);
        if (it == nodes.end()) return 0;
        const FakeNode& n = it->second;
        switch (v) {
            case verb::GET_PARAMETER: {
                if (pl == param::CONN_LIST_LEN && !n.conn_entries.empty())
                    return (uint32_t)n.conn_entries.size() | (n.long_form ? 0x80u : 0u);
                auto p = n.params.find(pl);
                return p == n.params.end() ? 0 : p->second;
            }
            case verb::GET_CONN_LIST: {
                const uint32_t per = n.long_form ? 2 : 4, bits = n.long_form ? 16 : 8;
                const uint32_t first = pl - pl % per;
                uint32_t r = 0;
                for (uint32_t i = 0; i < per && first + i < n.conn_entries.size(); ++i)
                    r |= n.conn_entries[first + i] << (i * bits);
                return r;
            }
            case verb::GET_CONN_SELECT:    return n.conn_select;
            case verb::GET_POWER_STATE:    return n.power;
            case verb::GET_PIN_CONTROL:    return n.pin_ctl;
            case verb::GET_CONFIG_DEFAULT: return n.config;
        }
        return 0;
    }
};

// The codec QEMU's hda-duplex presents (hw/audio/hda-codec.c), as the kernel
// read it in QEMU.
static FakeCodec QemuDuplex() {
    FakeCodec c;
    const uint32_t pcm = 0x000201FC;   // as seen: 16..96 kHz, 16 bit
    c.nodes[0].params = {{param::VENDOR_ID, 0x1AF40022}, {param::REVISION_ID, 0x00100101}, {param::NODE_COUNT, 0x00010001}};
    c.nodes[1].params = {{param::FG_TYPE, 0x01}, {param::NODE_COUNT, 0x00020004}, {param::PCM, pcm},
                         {param::STREAM_FORMATS, 1}, {param::AMP_IN_CAP, 0}, {param::AMP_OUT_CAP, 0}};
    c.nodes[2].params = {{param::WIDGET_CAP, 0x0000001D}, {param::PCM, pcm}, {param::STREAM_FORMATS, 1},
                         {param::AMP_OUT_CAP, 0x80004A4A}};
    c.nodes[3].params = {{param::WIDGET_CAP, 0x00400101}, {param::PIN_CAP, 0x10}};
    c.nodes[3].config = 0x00004010; c.nodes[3].pin_ctl = 0x40; c.nodes[3].conn_entries = {0x02};
    c.nodes[4].params = {{param::WIDGET_CAP, 0x0010011B}, {param::PCM, pcm}, {param::STREAM_FORMATS, 1},
                         {param::AMP_IN_CAP, 0x80004A4A}};
    c.nodes[4].conn_entries = {0x05};
    c.nodes[5].params = {{param::WIDGET_CAP, 0x00400001}, {param::PIN_CAP, 0x20}};
    c.nodes[5].config = 0x00805020; c.nodes[5].pin_ctl = 0x20;
    return c;
}

// The text the kernel logged for hda-duplex in QEMU
static const std::vector<std::string> kQemuDuplexText = {
    "codec 0: vendor 0x1af4 device 0x0022 rev 0x00100101, 1 function group(s), 4 widgets, 31 commands",
    "  group 0x01 audio, nodes 0x02+4 rates 16000,22050,32000,44100,48000,88200,96000 bits 16",
    "    0x02 audio-out stereo rates 16000,22050,32000,44100,48000,88200,96000 bits 16 out-amp 75 steps mute",
    "    0x03 pin stereo line-out/jack [out] cfg 0x00004010 ctl 0x40 <- 0x02",
    "    0x04 audio-in stereo rates 16000,22050,32000,44100,48000,88200,96000 bits 16 in-amp 75 steps mute <- 0x05",
    "    0x05 pin stereo line-in/jack [in] cfg 0x00805020 ctl 0x20",
};

// ---------------------------------------------------------------- controller model

struct Pending { uint32_t due; uint32_t resp; uint32_t ex; };

class FakeController final : public RegisterIo {
public:
    // Behaviour
    bool qemu_mode = true;            // CORBRP reset self-clears; stall after RINTCNT unless RINTFL cleared
    bool rst_stuck = false;           // CORBRP reset bit never clears
    bool run_stuck_off = false;       // CORB RUN never reads back as 1
    bool immediate_supported = true;
    uint8_t ring_caps = RINGSIZE_CAP_2 | RINGSIZE_CAP_16 | RINGSIZE_CAP_256;
    uint32_t latency_us = 0;          // codec response latency
    std::map<uint32_t, FakeCodec> codecs;
    std::map<uint32_t, uint32_t> late;   // command index -> extra delay (us)
    std::map<uint32_t, bool> drop;       // command index -> no response
    uint32_t answer_limit = 0xFFFFFFFFu; // responses after which codecs fall silent
    bool unsolicited_before_each = false;
    bool foreign_before_each = false;    // a response from codec 7 before each real one

    // Observations
    uint32_t now = 1000;
    uint32_t commands = 0;            // commands taken from the CORB or ICOI
    uint32_t stalls = 0;
    alignas(128) uint8_t dma[kDmaBytes];
    static constexpr uint32_t kDmaPhys = 0x00200000;

    FakeController() { std::memset(regs_, 0, sizeof regs_); std::memset(dma, 0xEE, sizeof dma);
                       regs_[CORBSIZE] = ring_caps; regs_[RIRBSIZE] = ring_caps; }
    void ApplyCaps() { regs_[CORBSIZE] = ring_caps; regs_[RIRBSIZE] = ring_caps; }
    DmaBuffer Buffer() { return DmaBuffer{dma, kDmaPhys, 0}; }

    uint8_t Read8(uint32_t o) override { Tick(); return regs_[o]; }
    uint16_t Read16(uint32_t o) override { Tick(); return Get16(o); }
    uint32_t Read32(uint32_t o) override { Tick(); return Get16(o) | (uint32_t)Get16(o + 2) << 16; }
    void Write8(uint32_t o, uint8_t v) override {
        Tick();
        if (o == RIRBSTS) {
            const uint8_t old = regs_[o];
            regs_[o] = (uint8_t)(old & ~v);
            if ((old & RIRBSTS_RINTFL) && !(regs_[o] & RIRBSTS_RINTFL)) { rirb_count_ = 0; RunCorb(); }
            return;
        }
        if (o == CORBSTS) { regs_[o] = (uint8_t)(regs_[o] & ~v); return; }
        if (o == CORBSIZE || o == RIRBSIZE) { regs_[o] = (uint8_t)((regs_[o] & 0xF0) | (v & 0x3)); return; }
        if (o == CORBCTL && run_stuck_off) v &= (uint8_t)~CORBCTL_RUN;
        regs_[o] = v;
        if (o == CORBCTL || o == RIRBCTL) RunCorb();
    }
    void Write16(uint32_t o, uint16_t v) override {
        Tick();
        if (o == CORBRP) {
            if (v & CORBRP_RST) { corb_rp_ = 0; Put16(o, qemu_mode ? 0 : CORBRP_RST); }
            else if (!rst_stuck) Put16(o, (uint16_t)corb_rp_);
            return;
        }
        if (o == RIRBWP) { if (v & RIRBWP_RST) { rirb_wp_ = 0; Put16(RIRBWP, 0); } return; }
        if (o == ICIS) {
            uint16_t s = Get16(ICIS);
            if (v & ICIS_IRV) s &= (uint16_t)~ICIS_IRV;
            if ((v & ICIS_ICB) && immediate_supported) {
                const uint32_t cmd = Get16(ICOI) | (uint32_t)Get16(ICOI + 2) << 16;
                uint32_t r, ex;
                if (Respond(cmd, &r, &ex)) { Put16(ICII, (uint16_t)r); Put16(ICII + 2, (uint16_t)(r >> 16)); s |= ICIS_IRV; }
                else s |= ICIS_ICB;                         // busy forever: codec silent
            }
            Put16(ICIS, s);
            return;
        }
        Put16(o, v);
        if (o == CORBWP) RunCorb();
    }
    void Write32(uint32_t o, uint32_t v) override { Tick(); Put16(o, (uint16_t)v); Put16(o + 2, (uint16_t)(v >> 16)); }
    uint32_t NowUs() override { Tick(); return now; }

    uint16_t Reg16(uint32_t o) const { return Get16(o); }
    uint8_t Reg8(uint32_t o) const { return regs_[o]; }
    uint32_t Reg32(uint32_t o) const { return Get16(o) | (uint32_t)Get16(o + 2) << 16; }
    void RaiseOverrun() { regs_[RIRBSTS] |= RIRBSTS_RIRBOIS; }
    // Unsolicited response arriving out of the blue
    void PushUnsolicited(uint32_t cad) { queue_.push_back({now, 0xABCD0000u, cad | RESPEX_UNSOL}); }

private:
    uint8_t regs_[kMmioSize];
    uint32_t corb_rp_ = 0, rirb_wp_ = 0, rirb_count_ = 0;
    std::deque<Pending> queue_;   // responses on their way to the RIRB
    uint32_t answered_ = 0;

    uint16_t Get16(uint32_t o) const { return (uint16_t)(regs_[o] | regs_[o + 1] << 8); }
    void Put16(uint32_t o, uint16_t v) { regs_[o] = (uint8_t)v; regs_[o + 1] = (uint8_t)(v >> 8); }
    uint32_t Entries(uint32_t reg) const { const uint32_t s = regs_[reg] & 3; return s == 2 ? 256 : s == 1 ? 16 : 2; }
    uint8_t* At(uint32_t base_reg, uint32_t off) {
        const uint32_t phys = Reg32(base_reg) & ~0x7Fu;
        return dma + (phys - kDmaPhys) + off;
    }

    // Codec answer to cmd, false when the codec stays silent
    bool Respond(uint32_t cmd, uint32_t* r, uint32_t* ex) {
        const uint32_t index = commands++;
        const uint32_t cad = cmd >> 28;
        auto it = codecs.find(cad);
        if (it == codecs.end() || drop.count(index) || answered_ >= answer_limit) return false;
        ++answered_;
        *r = it->second.Answer(cmd);
        *ex = cad;
        return true;
    }

    void RunCorb() {
        if (!(regs_[CORBCTL] & CORBCTL_RUN) || !(regs_[RIRBCTL] & RIRBCTL_DMAEN)) return;
        const uint32_t n = Entries(CORBSIZE);
        while (corb_rp_ != (Get16(CORBWP) & 0xFFu) % n) {
            corb_rp_ = (corb_rp_ + 1) % n;
            Put16(CORBRP, (uint16_t)corb_rp_);
            uint32_t cmd; std::memcpy(&cmd, At(CORBLBASE, corb_rp_ * 4), 4);
            const uint32_t index = commands;
            uint32_t r, ex;
            if (!Respond(cmd, &r, &ex)) continue;
            uint32_t due = now + latency_us;
            auto l = late.find(index);
            if (l != late.end()) due += l->second;
            if (unsolicited_before_each) queue_.push_back({due, 0x12340000u, (cmd >> 28) | RESPEX_UNSOL});
            if (foreign_before_each) queue_.push_back({due, 0xDEADBEEFu, 7});
            queue_.push_back({due, r, ex});
        }
        Deliver();
    }

    void Deliver() {
        if (!(regs_[RIRBCTL] & RIRBCTL_DMAEN)) return;
        const uint32_t n = Entries(RIRBSIZE);
        while (!queue_.empty() && (int32_t)(now - queue_.front().due) >= 0) {
            const uint32_t limit = Get16(RINTCNT) ? Get16(RINTCNT) : 256;
            if (qemu_mode && rirb_count_ >= limit) { ++stalls; return; }   // as QEMU: wait for RINTFL to clear
            const Pending p = queue_.front(); queue_.pop_front();
            rirb_wp_ = (rirb_wp_ + 1) % n;
            std::memcpy(At(RIRBLBASE, rirb_wp_ * 8), &p.resp, 4);
            std::memcpy(At(RIRBLBASE, rirb_wp_ * 8 + 4), &p.ex, 4);
            Put16(RIRBWP, (uint16_t)rirb_wp_);
            if (++rirb_count_ >= limit && (regs_[RIRBCTL] & RIRBCTL_RINTCTL)) regs_[RIRBSTS] |= RIRBSTS_RINTFL;
        }
    }

    void Tick() { ++now; Deliver(); }
};

static std::vector<std::string> Describe(const Codec& c) {
    std::vector<std::string> out;
    DescribeCodec(c, [](void* ctx, const char* line) { static_cast<std::vector<std::string>*>(ctx)->push_back(line); }, &out);
    return out;
}

static bool SameText(const std::vector<std::string>& got, const std::vector<std::string>& want) {
    if (got == want) return true;
    std::printf("  text differs:\n");
    for (size_t i = 0; i < got.size() || i < want.size(); ++i) {
        const std::string g = i < got.size() ? got[i] : "<none>", w = i < want.size() ? want[i] : "<none>";
        if (g != w) std::printf("    got  %s\n    want %s\n", g.c_str(), w.c_str());
    }
    return false;
}

static Codec g_codec;   // large: keep off the stack

// ---------------------------------------------------------------- transport tests

static void test_ring_start() {
    FakeController h;
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    EXPECT(t.Running() && t.CorbEntries() == 256 && t.RirbEntries() == 256);
    EXPECT(h.Reg32(CORBLBASE) == FakeController::kDmaPhys);
    EXPECT(h.Reg32(RIRBLBASE) == FakeController::kDmaPhys + kCorbBytes);
    EXPECT((h.Reg8(RIRBCTL) & (RIRBCTL_DMAEN | RIRBCTL_RINTCTL)) == (RIRBCTL_DMAEN | RIRBCTL_RINTCTL));
    EXPECT(h.Reg8(CORBCTL) & CORBCTL_RUN);
    EXPECT(h.Reg32(INTCTL) == 0);                  // polled: no interrupts

    FakeController r;                              // reset bit reads back (real hardware)
    r.qemu_mode = false;
    CorbRirb t2;
    EXPECT(t2.Start(r, r.Buffer()) == RingResult::Ok);

    FakeController s;                              // only 16-entry rings
    s.ring_caps = RINGSIZE_CAP_16; s.ApplyCaps();
    CorbRirb t3;
    EXPECT(t3.Start(s, s.Buffer()) == RingResult::Ok && t3.CorbEntries() == 16);
}

static void test_ring_failures_bounded() {
    FakeController h; h.ring_caps = 0; h.ApplyCaps();
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::NoRingSize && !t.Running());

    FakeController r; r.qemu_mode = false; r.rst_stuck = true;
    CorbRirb t2;
    uint32_t t0 = r.now;
    EXPECT(t2.Start(r, r.Buffer()) == RingResult::CorbResetTimeout);
    EXPECT(r.now - t0 < 4 * kRingTimeoutUs);

    FakeController s; s.run_stuck_off = true;
    CorbRirb t3;
    t0 = s.now;
    EXPECT(t3.Start(s, s.Buffer()) == RingResult::StartTimeout && !t3.Running());
    EXPECT(s.now - t0 < 4 * kRingTimeoutUs);

    uint32_t v;
    EXPECT(t3.Send(0, &v) == CmdStatus::NotReady);
    Immediate im;
    EXPECT(im.Send(0, &v) == CmdStatus::NotReady);
}

static void test_many_commands_wrap_rings() {
    // 600 commands: both rings wrap twice; QEMU's pause after each response
    // must be released every time.
    FakeController h;
    h.codecs[0] = QemuDuplex();
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    bool all = true;
    for (int i = 0; i < 600; ++i) {
        uint32_t v = 0;
        all &= t.Send(MakeVerb(0, 0, verb::GET_PARAMETER, param::VENDOR_ID), &v) == CmdStatus::Ok && v == 0x1AF40022;
    }
    EXPECT(all);
    EXPECT(t.Stats().sent == 600 && t.Stats().answered == 600 && t.Stats().timeouts == 0);
}

static void test_without_rintctl_qemu_stalls() {
    // Regression: the stall QEMU showed before RINTCTL was set. The fake
    // reproduces it, proving the fake models it and the fix is needed.
    FakeController h;
    h.codecs[0] = QemuDuplex();
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    h.Write8(RIRBCTL, RIRBCTL_DMAEN);              // undo the fix
    uint32_t v;
    EXPECT(t.Send(MakeVerb(0, 0, verb::GET_PARAMETER, 0), &v) == CmdStatus::Ok);
    EXPECT(t.Send(MakeVerb(0, 0, verb::GET_PARAMETER, 0), &v) == CmdStatus::Timeout);
    EXPECT(h.stalls > 0);
}

static void test_silent_codec_times_out() {
    FakeController h;                              // no codec at address 0
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    uint32_t v = 0x55;
    const uint32_t t0 = h.now;
    EXPECT(t.Send(MakeVerb(0, 0, verb::GET_PARAMETER, 0), &v) == CmdStatus::Timeout);
    EXPECT(h.now - t0 > kCommandTimeoutUs && h.now - t0 < kCommandTimeoutUs + 2000);
    EXPECT(t.Stats().timeouts == 1);
}

static void test_late_response_not_misattributed() {
    FakeController h;
    h.codecs[0] = QemuDuplex();
    h.latency_us = 500;
    h.late[0] = kCommandTimeoutUs;                 // first answer arrives after its timeout, and
                                                   // before the next command's own answer
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    uint32_t v = 0;
    EXPECT(t.Send(MakeVerb(0, 0, verb::GET_PARAMETER, param::VENDOR_ID), &v) == CmdStatus::Timeout);
    EXPECT(t.Send(MakeVerb(0, 0, verb::GET_PARAMETER, param::NODE_COUNT), &v) == CmdStatus::Ok);
    EXPECT(v == 0x00010001);                       // its own answer, not the late vendor id
    EXPECT(t.Stats().dropped_stale == 1);
}

static void test_unsolicited_and_foreign_dropped() {
    FakeController h;
    h.codecs[0] = QemuDuplex();
    h.unsolicited_before_each = true;
    h.foreign_before_each = true;
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    h.PushUnsolicited(0);                          // one already waiting before the first command
    EXPECT(EnumerateCodec(t, 0, &g_codec));
    EXPECT(SameText(Describe(g_codec), kQemuDuplexText));
    EXPECT(t.Stats().dropped_unsol == 32);         // 31 interleaved + 1 waiting
    EXPECT(t.Stats().dropped_stale == 31);
    EXPECT(t.Stats().timeouts == 0);
}

static void test_overrun_counted() {
    FakeController h;
    h.codecs[0] = QemuDuplex();
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    h.RaiseOverrun();
    uint32_t v;
    EXPECT(t.Send(MakeVerb(0, 0, verb::GET_PARAMETER, 0), &v) == CmdStatus::Ok);
    EXPECT(t.Stats().overruns == 1);
    EXPECT((h.Reg8(RIRBSTS) & RIRBSTS_RIRBOIS) == 0);   // cleared
}

static void test_slow_codec_within_timeout() {
    FakeController h;
    h.codecs[0] = QemuDuplex();
    h.latency_us = kCommandTimeoutUs / 2;
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    EXPECT(EnumerateCodec(t, 0, &g_codec) && g_codec.failures == 0);
}

// ---------------------------------------------------------------- enumeration tests

static void test_qemu_duplex_text() {
    FakeController h;
    h.codecs[0] = QemuDuplex();
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    EXPECT(EnumerateCodec(t, 0, &g_codec));
    EXPECT(SameText(Describe(g_codec), kQemuDuplexText));
    // Same codec, same text: a second walk is identical
    EXPECT(EnumerateCodec(t, 0, &g_codec));
    EXPECT(SameText(Describe(g_codec), kQemuDuplexText));
    // The structure, not only the text
    const Widget* dac = FindWidget(g_codec, 2);
    const Widget* out = FindWidget(g_codec, 3);
    EXPECT(dac && dac->type == kAudioOut && (dac->caps & WCAP_FORMAT_OVRD));
    EXPECT(out && out->type == kPin && out->conn_count == 1 && out->conns[0] == 2);
    EXPECT(out && (out->pin_caps & PINCAP_OUTPUT) && DefaultDeviceName(out->config_default) == std::string("line-out"));
}

static void test_immediate_same_topology() {
    FakeController h;
    h.codecs[0] = QemuDuplex();
    Immediate t;
    t.Start(h);
    EXPECT(EnumerateCodec(t, 0, &g_codec));
    EXPECT(SameText(Describe(g_codec), kQemuDuplexText));
    EXPECT(h.Reg8(CORBCTL) == 0);                  // no DMA involved

    FakeController n;                              // immediate interface not implemented
    n.codecs[0] = QemuDuplex();
    n.immediate_supported = false;
    Immediate u;
    u.Start(n);
    const uint32_t t0 = n.now;
    EXPECT(!EnumerateCodec(u, 0, &g_codec));
    EXPECT(n.now - t0 < 3 * kCommandTimeoutUs);
}

// A richer codec: mixers and selectors, ranges, a long-form list, overrides,
// a power widget, a digital pin and a modem group.
static FakeCodec RichCodec() {
    FakeCodec c;
    c.nodes[0].params = {{param::VENDOR_ID, 0x10EC0662}, {param::REVISION_ID, 0x00100300}, {param::NODE_COUNT, 0x00010002}};
    c.nodes[1].params = {{param::FG_TYPE, 0x01}, {param::NODE_COUNT, 0x00100008}, {param::PCM, 0x000E0560},
                         {param::AMP_OUT_CAP, 0x80051F17}};
    c.nodes[2].params = {{param::FG_TYPE, 0x02}, {param::NODE_COUNT, 0x00300002}};   // modem: not walked
    auto W = [&](uint32_t nid, uint32_t type, uint32_t extra) -> FakeNode& {
        FakeNode& n = c.nodes[nid]; n.params[param::WIDGET_CAP] = type << 20 | extra; return n;
    };
    W(0x10, kAudioOut, WCAP_STEREO | WCAP_OUT_AMP);                         // amp from the group
    W(0x11, kAudioOut, WCAP_STEREO | WCAP_FORMAT_OVRD | WCAP_DIGITAL).params[param::PCM] = 0x00020040;
    FakeNode& mix = W(0x12, kMixer, WCAP_STEREO | WCAP_IN_AMP | WCAP_AMP_OVRD | WCAP_CONN_LIST);
    mix.params[param::AMP_IN_CAP] = 0x80000000;
    mix.conn_entries = {0x10, 0x80 | 0x14, 0x18};                          // 0x10, range 0x11..0x14, 0x18
    FakeNode& sel = W(0x13, kSelector, WCAP_CONN_LIST);
    sel.conn_entries = {0x10, 0x11, 0x12}; sel.conn_select = 2;
    FakeNode& hp = W(0x14, kPin, WCAP_STEREO | WCAP_CONN_LIST | WCAP_UNSOL);
    hp.params[param::PIN_CAP] = PINCAP_OUTPUT | PINCAP_HP_DRIVE | PINCAP_PRESENCE | PINCAP_EAPD;
    hp.config = 0x0221401F; hp.pin_ctl = 0xC0; hp.conn_entries = {0x12, 0x13}; hp.long_form = true; hp.conn_select = 1;
    FakeNode& pw = W(0x15, kPower, WCAP_POWER_CTRL);
    pw.power = 0x33;
    FakeNode& sp = W(0x16, kPin, WCAP_DIGITAL | WCAP_CONN_LIST);
    sp.params[param::PIN_CAP] = PINCAP_OUTPUT; sp.config = 0x99430130; sp.conn_entries = {0x11};
    FakeNode& wide = W(0x17, kMixer, WCAP_CONN_LIST);
    for (uint32_t i = 0; i < 20; ++i) wide.conn_entries.push_back(0x40 + i);   // more than kept
    return c;
}

static void test_rich_topology() {
    FakeController h;
    h.codecs[2] = RichCodec();
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    EXPECT(EnumerateCodec(t, 2, &g_codec));
    const Codec& c = g_codec;
    EXPECT(c.address == 2 && c.group_count == 2 && c.widget_count == 8 && !c.truncated && c.failures == 0);
    EXPECT(c.groups[1].type == 2 && c.groups[1].widget_count == 0);    // modem group listed, not walked
    const Widget* dac = FindWidget(c, 0x10);
    EXPECT(dac && dac->amp_out_caps == 0x80051F17 && dac->pcm == 0x000E0560);   // inherited
    const Widget* spdif = FindWidget(c, 0x11);
    EXPECT(spdif && spdif->pcm == 0x00020040);                          // own formats
    const Widget* mix = FindWidget(c, 0x12);
    EXPECT(mix && mix->conn_count == 6 && mix->conns[1] == 0x11 && mix->conns[4] == 0x14 && mix->conns[5] == 0x18);
    EXPECT(mix && mix->amp_in_caps == 0x80000000);
    const Widget* hp = FindWidget(c, 0x14);
    EXPECT(hp && hp->conn_count == 2 && hp->conns[0] == 0x12 && hp->conns[1] == 0x13 && hp->conn_select == 1);
    EXPECT(hp && DefaultDeviceName(hp->config_default) == std::string("hp-out"));
    const Widget* pw = FindWidget(c, 0x15);
    EXPECT(pw && pw->type == kPower && pw->power_state == 3);
    const Widget* wide = FindWidget(c, 0x17);
    EXPECT(wide && wide->conn_count == kMaxConnections && (wide->flags & kWidgetConnTruncated) && wide->conn_list_len == 20);

    const std::vector<std::string> text = Describe(c);
    const std::vector<std::string> want = {
        "codec 2: vendor 0x10ec device 0x0662 rev 0x00100300, 2 function group(s), 8 widgets, 47 commands",
        "  group 0x01 audio, nodes 0x10+8 rates 44100,48000,96000,192000 bits 16,20,24",
        "    0x10 audio-out stereo rates 44100,48000,96000,192000 bits 16,20,24 out-amp 32 steps mute",
        "    0x11 audio-out stereo digital rates 48000 bits 16",
        "    0x12 mixer stereo in-amp 1 steps mute <- 0x10 0x11 0x12 0x13 0x14 0x18",
        "    0x13 selector mono <- 0x10 0x11 0x12*",
        "    0x14 pin stereo hp-out/jack [out,hp,detect,eapd] cfg 0x0221401f ctl 0xc0 <- 0x12 0x13*",
        "    0x15 power mono D3",
        "    0x16 pin mono digital spdif-out/fixed [out] cfg 0x99430130 ctl 0x00 <- 0x11",
        "    0x17 mixer mono <- 0x40 0x41 0x42 0x43 0x44 0x45 0x46 0x47 0x48 0x49 0x4a 0x4b 0x4c 0x4d 0x4e 0x4f ... (20 listed)",
        "  group 0x02 modem, nodes 0x30+2",
    };
    EXPECT(SameText(text, want));
}

static void test_codec_stops_answering() {
    FakeController h;
    h.codecs[0] = QemuDuplex();
    h.answer_limit = 10;                           // falls silent mid-walk
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    const uint32_t t0 = h.now;
    EnumerateCodec(t, 0, &g_codec);
    EXPECT(g_codec.abandoned && g_codec.failures == kMaxFailures);
    EXPECT(g_codec.commands == 10 + kMaxFailures);
    // Bounded: kMaxFailures timeouts plus a resync wait each
    EXPECT(h.now - t0 < kMaxFailures * (kCommandTimeoutUs + kResyncUs) + 20000);
    const std::vector<std::string> text = Describe(g_codec);
    EXPECT(!text.empty() && text[0].find("ABANDONED") != std::string::npos);
}

static void test_absent_or_bogus_codec() {
    FakeController h;
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    EXPECT(!EnumerateCodec(t, 3, &g_codec) && !g_codec.valid);
    EXPECT(g_codec.commands == 1);                 // gave up after the vendor id

    FakeController z;                              // answers, but all zeros
    z.codecs[0] = FakeCodec();
    CorbRirb t2;
    EXPECT(t2.Start(z, z.Buffer()) == RingResult::Ok);
    EXPECT(!EnumerateCodec(t2, 0, &g_codec));
}

static void test_nonsense_counts_are_bounded() {
    FakeController h;
    FakeCodec c;
    c.nodes[0].params = {{param::VENDOR_ID, 0x11112222}, {param::NODE_COUNT, 0x00F000FF}};   // 255 groups from 0xF0
    for (uint32_t g = 0xF0; g < 0x100; ++g)
        c.nodes[g].params = {{param::FG_TYPE, 1}, {param::NODE_COUNT, 0x000100FF}};            // 255 widgets each
    for (uint32_t n = 1; n < 0x100; ++n) {
        if (n >= 0xF0) continue;
        c.nodes[n].params[param::WIDGET_CAP] = (uint32_t)kMixer << 20 | WCAP_CONN_LIST;
        c.nodes[n].conn_entries = {0x05, 0x80 | 0x02};                                       // descending range
    }
    c.nodes[7].conn_entries.assign(100, 0x01);                                               // list too long
    h.codecs[0] = c;
    CorbRirb t;
    EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
    EXPECT(EnumerateCodec(t, 0, &g_codec));
    EXPECT(g_codec.truncated && g_codec.group_count == kMaxGroups && g_codec.widget_count == kMaxWidgets);
    const Widget* w = FindWidget(g_codec, 2);
    EXPECT(w && (w->flags & kWidgetConnInvalid) && w->conn_count == 1);
    const Widget* w7 = FindWidget(g_codec, 7);
    EXPECT(w7 && (w7->flags & kWidgetConnInvalid) && w7->conn_count == 0);
    EXPECT(g_codec.commands < 400);                // bounded walk
}

static void test_names() {
    EXPECT(WidgetTypeName(kPin) == std::string("pin") && WidgetTypeName(0x9) == std::string("reserved"));
    EXPECT(ConnectivityName(0x40000000) == std::string("none"));
    EXPECT(std::string(CmdStatusName(CmdStatus::Timeout)) == "timeout");
    EXPECT(std::string(RingResultName(RingResult::StartTimeout)).size() > 0);
}

int main() {
    struct { const char* name; void (*fn)(); } tests[] = {
        {"ring start", test_ring_start},
        {"ring failures bounded", test_ring_failures_bounded},
        {"600 commands wrap the rings", test_many_commands_wrap_rings},
        {"without RINTCTL QEMU stalls", test_without_rintctl_qemu_stalls},
        {"silent codec times out", test_silent_codec_times_out},
        {"late response not misattributed", test_late_response_not_misattributed},
        {"unsolicited and foreign responses dropped", test_unsolicited_and_foreign_dropped},
        {"overrun counted", test_overrun_counted},
        {"slow codec within timeout", test_slow_codec_within_timeout},
        {"QEMU hda-duplex topology text", test_qemu_duplex_text},
        {"immediate transport", test_immediate_same_topology},
        {"rich topology", test_rich_topology},
        {"codec stops answering", test_codec_stops_answering},
        {"absent or bogus codec", test_absent_or_bogus_codec},
        {"nonsense counts bounded", test_nonsense_counts_are_bounded},
        {"names", test_names},
    };
    int run = 0;
    for (auto& t : tests) {
        const int before = g_failed;
        ++run;
        t.fn();
        std::printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
    }
    if (g_failed) { std::printf("hda codec: %d expectation(s) failed\n", g_failed); return 1; }
    std::printf("hda codec: all %d tests passed\n", run);
    return 0;
}
