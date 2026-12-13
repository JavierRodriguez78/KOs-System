// Host tests of the HDA output path (hda_path.cpp): choosing the pin, finding
// the route to a DAC, programming it muted, unmuting and muting it, and the
// diagnostics when there is no usable route. The simulated codecs keep the
// state SET verbs change, so the tests read back what the codec holds.
//
//   cmake --build <build> --target hda_tests

#include "fake_hda.hpp"

namespace {

struct Rig {
    FakeController h;
    CorbRirb t;
    std::vector<std::string> diag;
    Rig(uint32_t cad, const FakeCodec& c) {
        h.codecs[cad] = c;
        EXPECT(t.Start(h, h.Buffer()) == RingResult::Ok);
        EXPECT(EnumerateCodec(t, (uint8_t)cad, &g_codec));
    }
    FakeCodec& codec(uint32_t cad) { return h.codecs[cad]; }
    static void Sink(void* ctx, const char* line) { static_cast<std::vector<std::string>*>(ctx)->push_back(line); }
};

std::vector<std::string> PathText(const Codec& c, const OutputPath& p) {
    std::vector<std::string> out;
    DescribePath(c, p, Rig::Sink, &out);
    return out;
}

FakeNode& Widget_(FakeCodec& c, uint32_t nid, uint32_t type, uint32_t caps) {
    FakeNode& n = c.nodes[nid];
    n.params[param::WIDGET_CAP] = type << 20 | caps;
    return n;
}

// An audio group at node 1 with widgets from first..first+count-1
FakeCodec Base(uint32_t first, uint32_t count) {
    FakeCodec c;
    c.nodes[0].params = {{param::VENDOR_ID, 0x11112222}, {param::NODE_COUNT, 0x00010001}};
    c.nodes[1].params = {{param::FG_TYPE, 1}, {param::NODE_COUNT, first << 16 | count},
                         {param::PCM, PCM_RATE_48000 | PCM_RATE_44100 | PCM_BITS_16},
                         {param::STREAM_FORMATS, FORMATS_PCM}};
    return c;
}

constexpr uint32_t kOutPin = 0x0010;            // pin caps: output
constexpr uint32_t kCfgLineOut = 0x01014010;    // jack, line-out, assoc 1 seq 0
constexpr uint32_t kCfgSpeaker = 0x90170110;    // fixed, speaker
constexpr uint32_t kCfgHp      = 0x0221401f;    // jack, hp-out

FakeNode& Pin(FakeCodec& c, uint32_t nid, uint32_t cfg, std::vector<uint32_t> conns, uint32_t pincaps = kOutPin) {
    FakeNode& n = Widget_(c, nid, kPin, WCAP_STEREO | WCAP_CONN_LIST);
    n.params[param::PIN_CAP] = pincaps;
    n.config = cfg;
    n.conn_entries = conns;
    return n;
}
FakeNode& Dac(FakeCodec& c, uint32_t nid, uint32_t extra = WCAP_OUT_AMP | WCAP_AMP_OVRD) {
    FakeNode& n = Widget_(c, nid, kAudioOut, WCAP_STEREO | extra);
    n.params[param::AMP_OUT_CAP] = 0x80003F30;  // mute, 63 steps, 0 dB at 0x30
    return n;
}

} // namespace

// ---------------------------------------------------------------- QEMU's codec

static void test_qemu_duplex_route() {
    Rig r(0, QemuDuplex());
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, Rig::Sink, &r.diag) == PathResult::Ok);
    EXPECT(r.diag == std::vector<std::string>{"  pin 0x03 line-out/jack: chosen"});
    EXPECT(p.length == 2 && p.Pin() == 0x03 && p.Dac() == 0x02 && p.rate == 48000 && p.format == 0x0011);
    EXPECT(p.can_mute && p.group == 0x01);

    const PathReport rep = ConfigurePath(r.t, g_codec, &p, Rig::Sink, &r.diag);
    EXPECT(rep.result == PathResult::Ok && rep.mismatches == 1);       // pin control, as in QEMU
    EXPECT(r.diag.back() == "    warning: pin control of 0x03 reads 0x0040, expected 0x0000");
    EXPECT(p.pin_always_on);
    FakeNode& dac = r.codec(0).nodes[2];
    FakeNode& pin = r.codec(0).nodes[3];
    EXPECT(dac.format == 0x0011 && dac.stream == 0);
    EXPECT((dac.amps[{true, 0, true}] & 0xFF) == (AMP_MUTE | 0x4A));   // 0 dB, muted
    EXPECT((dac.amps[{true, 0, false}] & 0xFF) == (AMP_MUTE | 0x4A));
    EXPECT(pin.pin_ctl == 0x40);                                      // QEMU keeps it: the amp silences
    EXPECT(PathText(g_codec, p) == std::vector<std::string>{
        "output: codec 0 pin 0x03 line-out <- 0x02 audio-out, 48000 Hz 16-bit stereo (format 0x0011), muted"
        " (pin always enabled: silenced by the amps)"});

    EXPECT(SetPathMuted(r.t, g_codec, &p, false) == CmdStatus::Ok && !p.muted);
    EXPECT(pin.pin_ctl == PINCTL_OUT_EN && dac.amps[{true, 0, true}] == 0x4A && dac.amps[{true, 0, false}] == 0x4A);
    EXPECT(SetPathMuted(r.t, g_codec, &p, true) == CmdStatus::Ok && p.muted);
    EXPECT(dac.amps[{true, 0, true}] == (AMP_MUTE | 0x4A));
}

static void test_enumeration_is_read_only() {
    Rig r(0, RichCodec());
    for (uint32_t cmd : r.codec(0).log) EXPECT(!FakeCodec::IsSet(cmd));
    EXPECT(!r.codec(0).log.empty());
    OutputPath p;
    const size_t before = r.codec(0).log.size();
    FindOutputPath(g_codec, &p, nullptr, nullptr);
    EXPECT(r.codec(0).log.size() == before);           // choosing sends nothing
}

// Nothing in ConfigurePath may make sound: no amp written unmuted, no pin
// output enabled.
static void test_configure_never_unmutes() {
    Rig r(2, RichCodec());
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::Ok);
    const size_t from = r.codec(2).log.size();
    EXPECT(ConfigurePath(r.t, g_codec, &p, nullptr, nullptr).result == PathResult::Ok);
    const std::vector<uint32_t>& log = r.codec(2).log;
    bool ok = true;
    for (size_t i = from; i < log.size(); ++i) {
        const uint32_t cmd = log[i];
        if (FakeCodec::IsVerb4(cmd) && ((cmd >> 16) & 0xF) == verb::SET_AMP_GAIN_MUTE) {
            const uint32_t nid = (cmd >> 20) & 0xFF;
            const Widget* w = FindWidget(g_codec, (uint8_t)nid);
            const uint32_t caps = (cmd & AMP_SET_OUTPUT) ? w->amp_out_caps : w->amp_in_caps;
            if ((caps & AMPCAP_MUTE) && !(cmd & AMP_MUTE)) ok = false;
        }
        if (!FakeCodec::IsVerb4(cmd) && ((cmd >> 8) & 0xFFF) == verb::SET_PIN_CONTROL && (cmd & (PINCTL_OUT_EN | PINCTL_HP_EN)))
            ok = false;
    }
    EXPECT(ok);
}

static void test_mute_unmute_order() {
    Rig r(0, QemuDuplex());
    OutputPath p;
    FindOutputPath(g_codec, &p, nullptr, nullptr);
    ConfigurePath(r.t, g_codec, &p, nullptr, nullptr);
    auto kinds = [&](size_t from) {               // 'P' pin control, 'A' amp
        std::string k;
        const auto& log = r.codec(0).log;
        for (size_t i = from; i < log.size(); ++i) {
            if (FakeCodec::IsVerb4(log[i]) && ((log[i] >> 16) & 0xF) == verb::SET_AMP_GAIN_MUTE) k += 'A';
            else if (!FakeCodec::IsVerb4(log[i]) && ((log[i] >> 8) & 0xFFF) == verb::SET_PIN_CONTROL) k += 'P';
        }
        return k;
    };
    size_t from = r.codec(0).log.size();
    SetPathMuted(r.t, g_codec, &p, false);
    EXPECT(kinds(from) == "PA");                  // pin on while still muted, then the amp
    from = r.codec(0).log.size();
    SetPathMuted(r.t, g_codec, &p, true);
    EXPECT(kinds(from) == "AP");                  // amp muted first, then the pin off
}

// ---------------------------------------------------------------- routes

static void test_rich_route_through_mixer() {
    Rig r(2, RichCodec());
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, Rig::Sink, &r.diag) == PathResult::Ok);
    EXPECT(r.diag == std::vector<std::string>{"  pin 0x14 hp-out/jack: chosen"});
    EXPECT(p.length == 3 && p.nids[0] == 0x14 && p.nids[1] == 0x12 && p.nids[2] == 0x10);
    EXPECT(p.sel[0] == 0 && p.sel[1] == 0);
    EXPECT(ConfigurePath(r.t, g_codec, &p, Rig::Sink, &r.diag).mismatches == 0);
    FakeCodec& c = r.codec(2);
    EXPECT(c.nodes[0x14].conn_select == 0);                         // pin has two inputs
    EXPECT(c.nodes[0x14].eapd == EAPD_ENABLE);
    EXPECT(c.nodes[0x10].amps[{true, 0, true}] == (AMP_MUTE | 0x17));
    for (uint32_t k = 0; k < 6; ++k) EXPECT(c.nodes[0x12].amps[{false, k, true}] & AMP_MUTE);

    EXPECT(SetPathMuted(r.t, g_codec, &p, false) == CmdStatus::Ok);
    EXPECT(c.nodes[0x14].pin_ctl == (PINCTL_OUT_EN | PINCTL_HP_EN));   // headphone drive
    EXPECT(c.nodes[0x10].amps[{true, 0, true}] == 0x17);
    EXPECT(c.nodes[0x12].amps[{false, 0, true}] == 0);             // the route's input open
    for (uint32_t k = 1; k < 6; ++k) EXPECT(c.nodes[0x12].amps[{false, k, true}] & AMP_MUTE);   // others stay muted
    EXPECT(PathText(g_codec, p) == std::vector<std::string>{
        "output: codec 2 pin 0x14 hp-out <- 0x12 mixer <- 0x10 audio-out, 48000 Hz 16-bit stereo (format 0x0011), unmuted"});
}

static void test_pin_preference() {
    FakeCodec c = Base(0x02, 4);
    Dac(c, 0x02);
    Pin(c, 0x03, kCfgHp, {0x02}, kOutPin | PINCAP_HP_DRIVE);
    Pin(c, 0x04, kCfgSpeaker, {0x02});
    Pin(c, 0x05, kCfgLineOut, {0x02});
    {
        Rig r(0, c);
        OutputPath p;
        EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::Ok && p.Pin() == 0x05);   // line-out first
    }
    c.nodes[5].conn_entries = {0x04};             // line-out now leads to no DAC
    Rig r(0, c);
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, Rig::Sink, &r.diag) == PathResult::Ok && p.Pin() == 0x04);    // then speaker
    EXPECT(r.diag == (std::vector<std::string>{
        "  pin 0x05 line-out/jack: no route to a usable DAC within 5 widgets",
        "  pin 0x04 speaker/fixed: chosen"}));
}

static void test_no_usable_output_explained() {
    FakeCodec c = Base(0x02, 8);
    Dac(c, 0x02, WCAP_DIGITAL);                                   // digital converter
    FakeNode& mono = Dac(c, 0x03, 0);
    mono.params[param::WIDGET_CAP] = (uint32_t)kAudioOut << 20;   // mono
    FakeNode& narrow = Dac(c, 0x04, WCAP_FORMAT_OVRD);
    narrow.params[param::PCM] = PCM_RATE_48000 | (1u << 16);      // 8-bit only
    narrow.params[param::STREAM_FORMATS] = FORMATS_PCM;
    Pin(c, 0x05, kCfgLineOut, {0x02, 0x03, 0x04});
    FakeNode& spdif = Pin(c, 0x06, 0x01441020, {0x02});
    spdif.params[param::WIDGET_CAP] |= WCAP_DIGITAL;
    Pin(c, 0x07, 0x40014010, {0x03});                             // port connectivity: none
    Pin(c, 0x08, 0x01a19020, {}, 0x20);                           // mic jack, input only
    Rig r(0, c);
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, Rig::Sink, &r.diag) == PathResult::NoRoute && !p.valid);
    EXPECT(r.diag == (std::vector<std::string>{
        "  pin 0x05 line-out/jack: no route to a usable DAC within 5 widgets",
        "    dac 0x02 reachable but unusable: digital",
        "    dac 0x03 reachable but unusable: mono",
        "    dac 0x04 reachable but unusable: no 16-bit samples",
        "  pin 0x07 line-out/none: not connected",
        "  pin 0x06 spdif-out/jack: digital",
        "  pin 0x08 mic-in/jack: input only"}));
    EXPECT(PathText(g_codec, p) == std::vector<std::string>{"output: none"});
    EXPECT(ConfigurePath(r.t, g_codec, &p, nullptr, nullptr).result == PathResult::NoRoute);
    EXPECT(SetPathMuted(r.t, g_codec, &p, false) == CmdStatus::NotReady);

    FakeCodec none = Base(0x02, 1);
    Dac(none, 0x02);
    Rig r2(0, none);
    std::vector<std::string> d;
    EXPECT(FindOutputPath(g_codec, &p, Rig::Sink, &d) == PathResult::NoRoute);
    EXPECT(d == std::vector<std::string>{"  codec 0: no pins"});
}

static void test_44k1_only_dac() {
    FakeCodec c = Base(0x02, 2);
    FakeNode& d = Dac(c, 0x02, WCAP_OUT_AMP | WCAP_AMP_OVRD | WCAP_FORMAT_OVRD);
    d.params[param::PCM] = PCM_RATE_44100 | PCM_BITS_16;
    d.params[param::STREAM_FORMATS] = FORMATS_PCM;
    Pin(c, 0x03, kCfgLineOut, {0x02});
    Rig r(0, c);
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::Ok);
    EXPECT(p.rate == 44100 && p.format == 0x4011);
    ConfigurePath(r.t, g_codec, &p, nullptr, nullptr);
    EXPECT(r.codec(0).nodes[2].format == 0x4011);
}

static void test_depth_limit_and_shortest() {
    // pin 0x02 <- sel 0x03 <- sel 0x04 <- sel 0x05 <- dac 0x06: 5 widgets, the most allowed
    FakeCodec c = Base(0x02, 8);
    Pin(c, 0x02, kCfgLineOut, {0x03});
    Widget_(c, 0x03, kSelector, WCAP_CONN_LIST).conn_entries = {0x04};
    Widget_(c, 0x04, kSelector, WCAP_CONN_LIST).conn_entries = {0x05};
    Widget_(c, 0x05, kSelector, WCAP_CONN_LIST).conn_entries = {0x06};
    Dac(c, 0x06);
    {
        Rig r(0, c);
        OutputPath p;
        EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::Ok && p.length == 5);
    }
    // One more selector: 6 widgets, beyond the limit
    c.nodes[5].conn_entries = {0x07};
    Widget_(c, 0x07, kSelector, WCAP_CONN_LIST).conn_entries = {0x06};
    {
        Rig r(0, c);
        OutputPath p;
        EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::NoRoute);
    }
    // ...but a shorter way, listed second, is found and preferred
    c.nodes[3].conn_entries = {0x04, 0x08};
    Widget_(c, 0x08, kMixer, WCAP_CONN_LIST).conn_entries = {0x06};
    Rig r(0, c);
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::Ok);
    EXPECT(p.length == 4 && p.nids[1] == 0x03 && p.nids[2] == 0x08 && p.sel[1] == 1);
    ConfigurePath(r.t, g_codec, &p, nullptr, nullptr);
    EXPECT(r.codec(0).nodes[3].conn_select == 1);               // selector switched to the route
}

static void test_cycles_terminate() {
    FakeCodec c = Base(0x02, 5);
    Pin(c, 0x02, kCfgLineOut, {0x03});
    Widget_(c, 0x03, kMixer, WCAP_CONN_LIST).conn_entries = {0x04, 0x03};
    Widget_(c, 0x04, kMixer, WCAP_CONN_LIST).conn_entries = {0x03, 0x02, 0x05};
    Dac(c, 0x05);
    Rig r(0, c);
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::Ok);
    EXPECT(p.length == 4 && p.nids[0] == 0x02 && p.nids[1] == 0x03 && p.nids[2] == 0x04 && p.nids[3] == 0x05);
    EXPECT(p.sel[0] == 0 && p.sel[1] == 0 && p.sel[2] == 2);
    // A pure loop with no DAC ends with no route
    c.nodes[4].conn_entries = {0x03};
    Rig r2(0, c);
    EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::NoRoute);
}

// ---------------------------------------------------------------- codec behaviour

static void test_unkept_values_warned() {
    FakeCodec c = QemuDuplex();
    c.ignore = kIgnoreFormat | kIgnoreAmps | kIgnorePinCtl;
    Rig r(0, c);
    OutputPath p;
    FindOutputPath(g_codec, &p, nullptr, nullptr);
    std::vector<std::string> d;
    const PathReport rep = ConfigurePath(r.t, g_codec, &p, Rig::Sink, &d);
    EXPECT(rep.result == PathResult::Ok && rep.mismatches == 3);
    EXPECT(d == (std::vector<std::string>{
        "    warning: converter format of 0x02 reads 0x0000, expected 0x0011",
        "    warning: output amp of 0x02 reads 0x0080, expected 0x00ca",
        "    warning: pin control of 0x03 reads 0x0040, expected 0x0000"}));
}

static void test_power_state_wait() {
    FakeCodec c = QemuDuplex();
    c.ignore = kIgnoreNone;                       // count only power-state warnings
    c.power_delay = 10;                           // reaches D0 after a few polls
    {
        Rig r(0, c);
        OutputPath p;
        FindOutputPath(g_codec, &p, nullptr, nullptr);
        EXPECT(ConfigurePath(r.t, g_codec, &p, nullptr, nullptr).mismatches == 0);
    }
    c.power_delay = 100000;                       // never: bounded, then a warning
    Rig r(0, c);
    OutputPath p;
    FindOutputPath(g_codec, &p, nullptr, nullptr);
    std::vector<std::string> d;
    const PathReport rep = ConfigurePath(r.t, g_codec, &p, Rig::Sink, &d);
    EXPECT(rep.result == PathResult::Ok && rep.mismatches == 1 && rep.commands < 100);
    EXPECT(!d.empty() && d[0].find("power state of 0x01") != std::string::npos);
}

static void test_codec_dies_during_setup() {
    Rig r(0, QemuDuplex());
    OutputPath p;
    FindOutputPath(g_codec, &p, nullptr, nullptr);
    r.h.answer_limit = r.h.commands + 3;          // answers 3 more commands, then silence
    const uint32_t t0 = r.h.now;
    const PathReport rep = ConfigurePath(r.t, g_codec, &p, nullptr, nullptr);
    EXPECT(rep.result == PathResult::CommandFailed);
    EXPECT(r.h.now - t0 < 2 * kCommandTimeoutUs);  // stops at the first unanswered command
    EXPECT(SetPathMuted(r.t, g_codec, &p, false) == CmdStatus::Timeout && p.muted);
}

static void test_route_without_mute() {
    FakeCodec c = Base(0x02, 2);
    FakeNode& d = Dac(c, 0x02);
    d.params[param::AMP_OUT_CAP] = 0x00003F30;   // gain only, no mute
    Pin(c, 0x03, kCfgLineOut, {0x02});
    Rig r(0, c);
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::Ok && !p.can_mute);
    EXPECT(ConfigurePath(r.t, g_codec, &p, nullptr, nullptr).mismatches == 0);
    EXPECT(r.codec(0).nodes[3].pin_ctl == 0);    // silence comes from the pin
    EXPECT(PathText(g_codec, p) == std::vector<std::string>{
        "output: codec 0 pin 0x03 line-out <- 0x02 audio-out, 48000 Hz 16-bit stereo (format 0x0011), muted"
        " (no mute-capable amp: silenced by disabling the pin)"});
}

// Pin control ignored and no mute: the route cannot be kept silent
static void test_cannot_silence() {
    FakeCodec c = Base(0x02, 2);
    FakeNode& d = Dac(c, 0x02);
    d.params[param::AMP_OUT_CAP] = 0x00003F30;   // no mute
    FakeNode& pin = Pin(c, 0x03, kCfgLineOut, {0x02});
    pin.pin_ctl = PINCTL_OUT_EN;
    c.ignore = kIgnorePinCtl;
    Rig r(0, c);
    OutputPath p;
    EXPECT(FindOutputPath(g_codec, &p, nullptr, nullptr) == PathResult::Ok);
    std::vector<std::string> diag;
    EXPECT(ConfigurePath(r.t, g_codec, &p, Rig::Sink, &diag).result == PathResult::CannotSilence);
    EXPECT(diag.back() == "    pin 0x03 stays enabled and no amplifier on the route can mute");
}

static void test_format_word() {
    EXPECT(MakeFormat(48000, 2) == 0x0011);
    EXPECT(MakeFormat(44100, 2) == 0x4011);
    EXPECT(MakeFormat(48000, 1) == 0x0010);
    EXPECT(MakeVerb16(1, 0x02, verb::SET_AMP_GAIN_MUTE, 0xB0CA) == 0x1023B0CAu);
    EXPECT(std::string(PathResultName(PathResult::NoRoute)) == "no usable analog output");
}

int main() {
    struct { const char* name; void (*fn)(); } tests[] = {
        {"QEMU duplex route", test_qemu_duplex_route},
        {"enumeration is read-only", test_enumeration_is_read_only},
        {"configure never unmutes", test_configure_never_unmutes},
        {"mute/unmute order", test_mute_unmute_order},
        {"route through a mixer", test_rich_route_through_mixer},
        {"pin preference", test_pin_preference},
        {"no usable output explained", test_no_usable_output_explained},
        {"44.1 kHz-only DAC", test_44k1_only_dac},
        {"depth limit and shortest route", test_depth_limit_and_shortest},
        {"cycles terminate", test_cycles_terminate},
        {"values the codec does not keep", test_unkept_values_warned},
        {"power state wait bounded", test_power_state_wait},
        {"codec dies during setup", test_codec_dies_during_setup},
        {"route without a mute", test_route_without_mute},
        {"route that cannot be silenced", test_cannot_silence},
        {"format word and verbs", test_format_word},
    };
    int run = 0;
    for (auto& t : tests) {
        const int before = g_failed;
        ++run;
        t.fn();
        std::printf("%s %s\n", g_failed == before ? "PASS" : "FAIL", t.name);
    }
    if (g_failed) { std::printf("hda path: %d expectation(s) failed\n", g_failed); return 1; }
    std::printf("hda path: all %d tests passed\n", run);
    return 0;
}
