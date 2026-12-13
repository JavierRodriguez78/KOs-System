// HDA output path: choice, route search and programming (see hda_path.hpp).
// No kernel dependencies: the host tests build this file too.

#include <drivers/audio/hda/hda_path.hpp>
#include <drivers/audio/hda/hda_text.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

namespace {

void Emit(LineSink sink, void* ctx, const TextLine& l) { if (sink) sink(ctx, l.Str()); }

uint32_t Device(uint32_t cfg) { return (cfg >> 20) & 0xF; }
uint32_t Connectivity(uint32_t cfg) { return (cfg >> 30) & 0x3; }
constexpr uint32_t kDevLineOut = 0x0, kDevSpeaker = 0x1, kDevHpOut = 0x2;
constexpr uint32_t kConnNone = 0x1;

// Lower is preferred: line-out, speaker, headphones, other outputs, then
// jacks whose default use is an input but that can drive an output.
uint32_t PinRank(const Widget& w) {
    const uint32_t dev = Device(w.config_default);
    uint32_t rank;
    if (dev == kDevLineOut) rank = 0;
    else if (dev == kDevSpeaker) rank = 1;
    else if (dev == kDevHpOut) rank = 2;
    else if (dev <= 0x7) rank = 3;
    else rank = 4;
    uint32_t assoc = (w.config_default >> 4) & 0xF;
    if (assoc == 0) assoc = 0x10;                 // no association: last
    const uint32_t seq = w.config_default & 0xF;
    return rank << 24 | assoc << 16 | seq << 8 | w.nid;
}

// Why a DAC cannot carry the stream, or nullptr when it can.
const char* DacProblem(const Widget& w) {
    if (w.flags & kWidgetIncomplete) return "not fully read";
    if (w.caps & WCAP_DIGITAL) return "digital";
    if (!(w.caps & WCAP_STEREO)) return "mono";
    if (!(w.formats & FORMATS_PCM)) return "no PCM";
    if (!(w.pcm & PCM_BITS_16)) return "no 16-bit samples";
    if (!(w.pcm & (PCM_RATE_48000 | PCM_RATE_44100))) return "neither 48 nor 44.1 kHz";
    return nullptr;
}

const char* PinProblem(const Widget& w) {
    if (w.flags & kWidgetIncomplete) return "not fully read";
    if (!(w.pin_caps & PINCAP_OUTPUT)) return "input only";
    if (w.caps & WCAP_DIGITAL) return "digital";
    if (Connectivity(w.config_default) == kConnNone) return "not connected";
    if (!(w.caps & WCAP_CONN_LIST) || w.conn_count == 0) return "no inputs";
    return nullptr;
}

// Breadth-first search from the pin through mixers and selectors to a usable
// DAC: the shortest route, ties broken by connection order. Unusable DACs on
// the way are reported once.
bool Route(const Codec& c, const Widget& pin, OutputPath* p, LineSink sink, void* ctx) {
    // Per node: whether seen, its parent and which input of the parent it is
    bool seen[256] = {};
    uint8_t parent[256] = {}, parent_sel[256] = {}, depth[256] = {};
    bool dac_reported[256] = {};
    uint8_t queue[kMaxWidgets + 1];
    uint32_t head = 0, tail = 0;
    queue[tail++] = pin.nid;
    seen[pin.nid] = true;
    while (head < tail) {
        const Widget* w = FindWidget(c, queue[head++]);
        if (!w) continue;
        for (uint32_t k = 0; k < w->conn_count; ++k) {
            const uint8_t n = w->conns[k];
            if (seen[n]) continue;
            const Widget* in = FindWidget(c, n);
            if (!in || in->group != pin.group) continue;
            if (in->type == kAudioOut) {
                if (const char* why = DacProblem(*in)) {
                    if (!dac_reported[n]) {
                        dac_reported[n] = true;
                        TextLine l;
                        l.S("    dac ").H(n, 2).S(" reachable but unusable: ").S(why);
                        Emit(sink, ctx, l);
                    }
                    continue;
                }
                // Found: walk back from the DAC to the pin
                seen[n] = true; parent[n] = w->nid; parent_sel[n] = (uint8_t)k; depth[n] = (uint8_t)(depth[w->nid] + 1);
                const uint32_t len = depth[n] + 1u;
                uint8_t cur = n;
                for (uint32_t i = len; i-- > 0;) {
                    p->nids[i] = cur;
                    if (i > 0) { p->sel[i - 1] = parent_sel[cur]; cur = parent[cur]; }
                }
                p->length = (uint8_t)len;
                p->sel[len - 1] = 0;
                return true;
            }
            if ((in->type != kMixer && in->type != kSelector) || (in->flags & kWidgetIncomplete)) continue;
            if (depth[w->nid] + 2u >= kMaxPathLen) continue;     // no room for a DAC after it
            seen[n] = true; parent[n] = w->nid; parent_sel[n] = (uint8_t)k; depth[n] = (uint8_t)(depth[w->nid] + 1);
            if (tail < sizeof queue) queue[tail++] = n;
        }
    }
    return false;
}

// ---------------------------------------------------------------- commands

class Commands {
public:
    Commands(CommandTransport& t, uint8_t cad) : t_(t), cad_(cad) {}
    bool Set(uint32_t nid, uint32_t verb12, uint32_t payload) {
        uint32_t r; return Do(MakeVerb(cad_, nid, verb12, payload), &r);
    }
    bool Set16(uint32_t nid, uint32_t verb4, uint32_t payload) {
        uint32_t r; return Do(MakeVerb16(cad_, nid, verb4, payload), &r);
    }
    bool Get(uint32_t nid, uint32_t verb12, uint32_t payload, uint32_t* r) { return Do(MakeVerb(cad_, nid, verb12, payload), r); }
    bool Get16(uint32_t nid, uint32_t verb4, uint32_t payload, uint32_t* r) { return Do(MakeVerb16(cad_, nid, verb4, payload), r); }
    bool failed = false;
    uint32_t count = 0;
private:
    bool Do(uint32_t cmd, uint32_t* r) {
        if (failed) return false;
        ++count;
        if (t_.Send(cmd, r) == CmdStatus::Ok) return true;
        failed = true;
        return false;
    }
    CommandTransport& t_;
    uint8_t cad_;
};

uint32_t ZeroDbGain(uint32_t caps) {
    const uint32_t off = AmpOffset(caps), steps = AmpSteps(caps);
    return off > steps ? steps : off;
}

// One amplifier on the route: which widget, output or input, which input.
struct Amp { uint8_t nid; bool output; uint8_t index; uint32_t caps; };

// Amplifiers that carry the stream, in route order from the DAC outwards.
uint32_t RouteAmps(const Codec& c, const OutputPath& p, Amp* amps, uint32_t max) {
    uint32_t n = 0;
    for (uint32_t i = p.length; i-- > 0;) {
        const Widget* w = FindWidget(c, p.nids[i]);
        if (!w) continue;
        const bool last = (i == p.length - 1u);
        // Input amplifier of the input the route uses (pins' input amps are for recording)
        if (!last && w->type != kPin && w->amp_in_caps && n < max)
            amps[n++] = Amp{w->nid, false, p.sel[i], w->amp_in_caps};
        if (w->amp_out_caps && n < max)
            amps[n++] = Amp{w->nid, true, 0, w->amp_out_caps};
    }
    return n;
}

bool SetAmp(Commands& cmd, const Amp& a, bool mute) {
    uint32_t pl = (a.output ? AMP_SET_OUTPUT : AMP_SET_INPUT) | AMP_SET_LEFT | AMP_SET_RIGHT |
                  (uint32_t)(a.index & 0xF) << 8 | ZeroDbGain(a.caps);
    if (mute && (a.caps & AMPCAP_MUTE)) pl |= AMP_MUTE;
    return cmd.Set16(a.nid, verb::SET_AMP_GAIN_MUTE, pl);
}

uint8_t PinControlOn(const Widget& pin) {
    uint8_t v = PINCTL_OUT_EN;
    if (Device(pin.config_default) == kDevHpOut && (pin.pin_caps & PINCAP_HP_DRIVE)) v |= PINCTL_HP_EN;
    return v;
}

void Mismatch(LineSink sink, void* ctx, uint32_t* count, const char* what, uint32_t nid, uint32_t got, uint32_t want) {
    ++*count;
    TextLine l;
    l.S("    warning: ").S(what).S(" of ").H(nid, 2).S(" reads ").H(got, 4).S(", expected ").H(want, 4);
    Emit(sink, ctx, l);
}

} // namespace

const char* PathResultName(PathResult r) {
    switch (r) {
        case PathResult::Ok:            return "ok";
        case PathResult::NoRoute:       return "no usable analog output";
        case PathResult::CommandFailed: return "codec stopped answering";
        case PathResult::CannotSilence: return "route cannot be silenced";
    }
    return "?";
}

PathResult FindOutputPath(const Codec& c, OutputPath* out, LineSink sink, void* ctx) {
    *out = OutputPath{};
    out->codec = c.address;
    // Pins in order of preference
    const Widget* pins[kMaxWidgets];
    uint32_t np = 0;
    for (uint32_t i = 0; i < c.widget_count; ++i)
        if (c.widgets[i].type == kPin) pins[np++] = &c.widgets[i];
    for (uint32_t i = 1; i < np; ++i)                      // insertion sort: few pins
        for (uint32_t j = i; j > 0 && PinRank(*pins[j]) < PinRank(*pins[j - 1]); --j) {
            const Widget* t = pins[j]; pins[j] = pins[j - 1]; pins[j - 1] = t;
        }
    if (np == 0) {
        TextLine l; l.S("  codec ").U(c.address).S(": no pins");
        Emit(sink, ctx, l);
        return PathResult::NoRoute;
    }
    for (uint32_t i = 0; i < np; ++i) {
        const Widget& pin = *pins[i];
        TextLine l;
        l.S("  pin ").H(pin.nid, 2).S(" ").S(DefaultDeviceName(pin.config_default)).S("/")
         .S(ConnectivityName(pin.config_default)).S(": ");
        if (const char* why = PinProblem(pin)) { l.S(why); Emit(sink, ctx, l); continue; }
        OutputPath p = *out;
        if (!Route(c, pin, &p, nullptr, nullptr)) {
            l.S("no route to a usable DAC within ").U(kMaxPathLen).S(" widgets");
            Emit(sink, ctx, l);
            Route(c, pin, &p, sink, ctx);                  // again, to list the unusable DACs
            continue;
        }
        const Widget* dac = FindWidget(c, p.Dac());
        p.valid = true;
        p.group = c.groups[pin.group].nid;
        p.rate = (dac->pcm & PCM_RATE_48000) ? 48000 : 44100;
        p.format = MakeFormat(p.rate, 2);
        p.muted = true;
        Amp amps[2 * kMaxPathLen];
        const uint32_t na = RouteAmps(c, p, amps, 2 * kMaxPathLen);
        for (uint32_t k = 0; k < na; ++k) if (amps[k].caps & AMPCAP_MUTE) p.can_mute = true;
        *out = p;
        l.S("chosen");
        Emit(sink, ctx, l);
        return PathResult::Ok;
    }
    return PathResult::NoRoute;
}

PathReport ConfigurePath(CommandTransport& t, const Codec& c, OutputPath* p, LineSink sink, void* ctx) {
    PathReport rep{PathResult::Ok, 0, 0};
    Commands cmd(t, p->codec);
    const Widget* pin = FindWidget(c, p->Pin());
    if (!p->valid || !pin) { rep.result = PathResult::NoRoute; return rep; }

    // 1. Power: the function group, then the route's widgets that have their own control
    cmd.Set(p->group, verb::SET_POWER_STATE, 0);
    uint32_t ps = 0xFF;
    for (int i = 0; i < 64 && !cmd.failed; ++i)            // bounded: a few command round trips
        if (cmd.Get(p->group, verb::GET_POWER_STATE, 0, &ps) && ((ps >> 4) & 0xF) == 0) break;
    if (!cmd.failed && ((ps >> 4) & 0xF) != 0) Mismatch(sink, ctx, &rep.mismatches, "power state", p->group, ps, 0);
    for (uint32_t i = 0; i < p->length; ++i) {
        const Widget* w = FindWidget(c, p->nids[i]);
        if (w && (w->caps & WCAP_POWER_CTRL)) cmd.Set(w->nid, verb::SET_POWER_STATE, 0);
    }

    // 2. Converter: format set, not attached to a stream (tag 0) until #32 starts one
    const Widget* dac = FindWidget(c, p->Dac());
    cmd.Set(dac->nid, verb::SET_CONVERTER_STREAM, 0);
    cmd.Set16(dac->nid, verb::SET_CONVERTER_FORMAT, p->format);

    // 3. Input selection on selectors and pins with several inputs
    for (uint32_t i = 0; i + 1 < p->length; ++i) {
        const Widget* w = FindWidget(c, p->nids[i]);
        if (w && w->type != kMixer && w->conn_count > 1) cmd.Set(w->nid, verb::SET_CONN_SELECT, p->sel[i]);
    }

    // 4. Silence: every input of the route's mixers muted (the other inputs
    // stay so for good), the route's amplifiers at 0 dB but muted, the pin's
    // output off. External amplifier (EAPD) on: still silent.
    for (uint32_t i = 0; i + 1 < p->length; ++i) {
        const Widget* w = FindWidget(c, p->nids[i]);
        if (!w || w->type != kMixer || !w->amp_in_caps) continue;
        for (uint32_t k = 0; k < w->conn_count; ++k) SetAmp(cmd, Amp{w->nid, false, (uint8_t)k, w->amp_in_caps}, true);
    }
    Amp amps[2 * kMaxPathLen];
    const uint32_t na = RouteAmps(c, *p, amps, 2 * kMaxPathLen);
    for (uint32_t k = 0; k < na; ++k) SetAmp(cmd, amps[k], true);
    cmd.Set(pin->nid, verb::SET_PIN_CONTROL, 0);
    if (pin->pin_caps & PINCAP_EAPD) cmd.Set(pin->nid, verb::SET_EAPD_BTL, EAPD_ENABLE);
    p->muted = true;

    // 5. Read back what can be read back
    uint32_t v;
    if (cmd.Get16(dac->nid, verb::GET_CONVERTER_FORMAT, 0, &v) && (v & 0xFFFF) != p->format)
        Mismatch(sink, ctx, &rep.mismatches, "converter format", dac->nid, v, p->format);
    for (uint32_t i = 0; i + 1 < p->length; ++i) {
        const Widget* w = FindWidget(c, p->nids[i]);
        if (w && w->type != kMixer && w->conn_count > 1 &&
            cmd.Get(w->nid, verb::GET_CONN_SELECT, 0, &v) && (v & 0xFF) != p->sel[i])
            Mismatch(sink, ctx, &rep.mismatches, "input selection", w->nid, v, p->sel[i]);
    }
    for (uint32_t k = 0; k < na; ++k) {
        const uint32_t want = ZeroDbGain(amps[k].caps) | ((amps[k].caps & AMPCAP_MUTE) ? AMP_MUTE : 0);
        const uint32_t q = (amps[k].output ? AMP_GET_OUTPUT : 0) | AMP_GET_LEFT | amps[k].index;
        if (cmd.Get16(amps[k].nid, verb::GET_AMP_GAIN_MUTE, q, &v) && (v & 0xFF) != want)
            Mismatch(sink, ctx, &rep.mismatches, amps[k].output ? "output amp" : "input amp", amps[k].nid, v, want);
    }
    if (cmd.Get(pin->nid, verb::GET_PIN_CONTROL, 0, &v) && (v & (PINCTL_OUT_EN | PINCTL_HP_EN)) != 0) {
        Mismatch(sink, ctx, &rep.mismatches, "pin control", pin->nid, v, 0);
        p->pin_always_on = true;
    }

    rep.commands = cmd.count;
    if (cmd.failed) rep.result = PathResult::CommandFailed;
    else if (p->pin_always_on && !p->can_mute) {
        rep.result = PathResult::CannotSilence;
        TextLine l;
        l.S("    pin ").H(pin->nid, 2).S(" stays enabled and no amplifier on the route can mute");
        Emit(sink, ctx, l);
    }
    return rep;
}

CmdStatus SetPathMuted(CommandTransport& t, const Codec& c, OutputPath* p, bool muted) {
    if (!p->valid) return CmdStatus::NotReady;
    Commands cmd(t, p->codec);
    const Widget* pin = FindWidget(c, p->Pin());
    Amp amps[2 * kMaxPathLen];
    const uint32_t na = RouteAmps(c, *p, amps, 2 * kMaxPathLen);
    if (muted) {
        // Amplifiers first, then the pin: no step makes sound
        for (uint32_t k = 0; k < na; ++k) SetAmp(cmd, amps[k], true);
        cmd.Set(pin->nid, verb::SET_PIN_CONTROL, 0);
    } else {
        cmd.Set(pin->nid, verb::SET_PIN_CONTROL, PinControlOn(*pin));
        for (uint32_t k = 0; k < na; ++k) SetAmp(cmd, amps[k], false);
    }
    if (cmd.failed) return CmdStatus::Timeout;
    p->muted = muted;
    return CmdStatus::Ok;
}

void DescribePath(const Codec& c, const OutputPath& p, LineSink sink, void* ctx) {
    TextLine l;
    if (!p.valid) { l.S("output: none"); Emit(sink, ctx, l); return; }
    const Widget* pin = FindWidget(c, p.Pin());
    l.S("output: codec ").U(p.codec).S(" pin ").H(p.Pin(), 2).S(" ")
     .S(pin ? DefaultDeviceName(pin->config_default) : "?");
    for (uint32_t i = 1; i < p.length; ++i) {
        const Widget* w = FindWidget(c, p.nids[i]);
        l.S(" <- ").H(p.nids[i], 2).S(" ").S(w ? WidgetTypeName(w->type) : "?");
    }
    l.S(", ").U(p.rate).S(" Hz 16-bit stereo (format ").H(p.format, 4).S("), ");
    l.S(p.muted ? "muted" : "unmuted");
    if (!p.can_mute) l.S(" (no mute-capable amp: silenced by disabling the pin)");
    else if (p.pin_always_on) l.S(" (pin always enabled: silenced by the amps)");
    Emit(sink, ctx, l);
}

}}}} // namespace
