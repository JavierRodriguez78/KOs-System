// Host tests of the HDA command transports (hda_command.cpp) and codec
// enumeration (hda_codec.cpp), against a simulated controller that runs the
// CORB/RIRB by "DMA" into host memory and a simulated codec. Faults QEMU
// cannot produce are injected: codecs that never answer or stop answering,
// late responses, unsolicited responses, responses from another codec,
// nonsense topologies, rings that do not reset or start.
//
//   cmake --build <build> --target hda_tests

#include "fake_hda.hpp"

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
