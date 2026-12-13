// HDA codec enumeration and its text description (see hda_codec.hpp).
// No kernel dependencies: the host tests build this file too.

#include <drivers/audio/hda/hda_codec.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

namespace {

// One codec walk: counts commands and gives up after kMaxFailures.
class Walker {
public:
    Walker(CommandTransport& t, Codec& c) : t_(t), c_(c) {}

    // GET verb; false (and *out = 0) when unanswered or the codec was abandoned
    bool Get(uint32_t nid, uint32_t verb12, uint32_t payload, uint32_t* out) {
        *out = 0;
        if (c_.abandoned) return false;
        ++c_.commands;
        if (t_.Send(MakeVerb(c_.address, nid, verb12, payload), out) == CmdStatus::Ok) return true;
        *out = 0;
        if (++c_.failures >= kMaxFailures) c_.abandoned = true;
        return false;
    }
    bool Param(uint32_t nid, uint32_t id, uint32_t* out) { return Get(nid, verb::GET_PARAMETER, id, out); }

private:
    CommandTransport& t_;
    Codec& c_;
};

void Zero(void* p, uint32_t n) {
    uint8_t* b = static_cast<uint8_t*>(p);
    while (n--) *b++ = 0;
}

// Read a widget's connection list into w->conns.
void ReadConnections(Walker& wk, Widget* w) {
    uint32_t len_raw;
    if (!wk.Param(w->nid, param::CONN_LIST_LEN, &len_raw)) { w->flags |= kWidgetIncomplete; return; }
    const bool long_form = (len_raw & 0x80) != 0;
    const uint32_t len = len_raw & 0x7F;
    w->conn_list_len = len;
    if (len == 0) return;
    if (len > kMaxConnListLen) { w->flags |= kWidgetConnInvalid; return; }

    const uint32_t per_response = long_form ? 2 : 4;
    const uint32_t bits = long_form ? 16 : 8;
    const uint32_t range_bit = 1u << (bits - 1);
    const uint32_t value_mask = range_bit - 1;
    uint32_t prev = 0;
    bool have_prev = false;
    uint32_t response = 0;
    for (uint32_t i = 0; i < len; ++i) {
        if (i % per_response == 0 && !wk.Get(w->nid, verb::GET_CONN_LIST, i, &response)) {
            w->flags |= kWidgetIncomplete;
            return;
        }
        const uint32_t entry = (response >> ((i % per_response) * bits)) & ((1u << bits) - 1);
        const uint32_t nid = entry & value_mask;
        uint32_t from = nid, to = nid;
        if (entry & range_bit) {
            // "prev..nid": prev itself is already in the list
            if (!have_prev || nid <= prev || nid - prev > kMaxConnListLen) {
                w->flags |= kWidgetConnInvalid;
                continue;
            }
            from = prev + 1;
        }
        for (uint32_t n = from; n <= to; ++n) {
            if (n == 0 || n > 0xFF) { w->flags |= kWidgetConnInvalid; continue; }  // not addressable
            if (w->conn_count < kMaxConnections) w->conns[w->conn_count++] = (uint8_t)n;
            else w->flags |= kWidgetConnTruncated;
        }
        prev = nid;
        have_prev = true;
    }
}

void ReadWidget(Walker& wk, const FunctionGroup& g, Widget* w) {
    uint32_t v;
    if (!wk.Param(w->nid, param::WIDGET_CAP, &w->caps)) { w->flags |= kWidgetIncomplete; return; }
    w->type = (uint8_t)WcapType(w->caps);

    // Amplifiers and formats come from the group unless the widget overrides them
    w->amp_in_caps = g.amp_in_caps;
    w->amp_out_caps = g.amp_out_caps;
    if (w->caps & WCAP_AMP_OVRD) {
        if ((w->caps & WCAP_IN_AMP) && !wk.Param(w->nid, param::AMP_IN_CAP, &w->amp_in_caps)) w->flags |= kWidgetIncomplete;
        if ((w->caps & WCAP_OUT_AMP) && !wk.Param(w->nid, param::AMP_OUT_CAP, &w->amp_out_caps)) w->flags |= kWidgetIncomplete;
    }
    if (!(w->caps & WCAP_IN_AMP)) w->amp_in_caps = 0;
    if (!(w->caps & WCAP_OUT_AMP)) w->amp_out_caps = 0;

    if (w->type == kAudioOut || w->type == kAudioIn) {
        w->pcm = g.pcm;
        w->formats = g.formats;
        if (w->caps & WCAP_FORMAT_OVRD) {
            if (!wk.Param(w->nid, param::PCM, &w->pcm)) w->flags |= kWidgetIncomplete;
            if (!wk.Param(w->nid, param::STREAM_FORMATS, &w->formats)) w->flags |= kWidgetIncomplete;
        }
    }
    if (w->type == kPin) {
        if (!wk.Param(w->nid, param::PIN_CAP, &w->pin_caps)) w->flags |= kWidgetIncomplete;
        if (!wk.Get(w->nid, verb::GET_CONFIG_DEFAULT, 0, &w->config_default)) w->flags |= kWidgetIncomplete;
        if (wk.Get(w->nid, verb::GET_PIN_CONTROL, 0, &v)) w->pin_control = (uint8_t)v;
        else w->flags |= kWidgetIncomplete;
    }
    if (w->caps & WCAP_CONN_LIST) {
        ReadConnections(wk, w);
        // A selector input chosen; meaningless for mixers (they sum every input)
        if (w->conn_count > 1 && w->type != kMixer && wk.Get(w->nid, verb::GET_CONN_SELECT, 0, &v))
            w->conn_select = (uint8_t)v;
    }
    if (w->caps & WCAP_POWER_CTRL) {
        if (wk.Get(w->nid, verb::GET_POWER_STATE, 0, &v)) w->power_state = (uint8_t)((v >> 4) & 0xF);
        else w->flags |= kWidgetIncomplete;
    }
}

} // namespace

bool EnumerateCodec(CommandTransport& t, uint8_t address, Codec* c) {
    Zero(c, sizeof *c);
    c->address = address;
    Walker wk(t, *c);

    // Root node: identity and where the function groups are
    if (!wk.Param(0, param::VENDOR_ID, &c->vendor_id)) return false;
    if (c->vendor_id == 0 || c->vendor_id == 0xFFFFFFFFu) return false;
    wk.Param(0, param::REVISION_ID, &c->revision);
    uint32_t nodes;
    if (!wk.Param(0, param::NODE_COUNT, &nodes)) return false;
    c->valid = true;
    c->first_group_nid = (uint8_t)((nodes >> 16) & 0xFF);
    c->group_nodes = (uint8_t)(nodes & 0xFF);
    uint32_t group_nodes = c->group_nodes;
    if (c->first_group_nid == 0) group_nodes = 0;                 // node 0 is the root
    if (c->first_group_nid + group_nodes > 0x100) { group_nodes = 0x100 - c->first_group_nid; c->truncated = true; }
    if (group_nodes > kMaxGroups) { group_nodes = kMaxGroups; c->truncated = true; }

    for (uint32_t gi = 0; gi < group_nodes && !c->abandoned; ++gi) {
        FunctionGroup& g = c->groups[c->group_count++];
        g.nid = (uint8_t)(c->first_group_nid + gi);
        uint32_t v;
        wk.Param(g.nid, param::FG_TYPE, &v);
        g.type = (uint8_t)(v & 0xFF);
        if (!wk.Param(g.nid, param::NODE_COUNT, &v)) continue;
        g.first_nid = (uint8_t)((v >> 16) & 0xFF);
        g.node_count = (uint8_t)(v & 0xFF);
        g.widget_first = c->widget_count;
        if (g.type != 1) continue;                                 // only audio groups are walked

        wk.Param(g.nid, param::AFG_CAP, &g.caps);
        wk.Param(g.nid, param::PCM, &g.pcm);
        wk.Param(g.nid, param::STREAM_FORMATS, &g.formats);
        wk.Param(g.nid, param::AMP_IN_CAP, &g.amp_in_caps);
        wk.Param(g.nid, param::AMP_OUT_CAP, &g.amp_out_caps);
        wk.Param(g.nid, param::POWER_STATES, &g.power_states);

        uint32_t count = g.node_count;
        if (g.first_nid == 0) { count = 0; c->truncated = true; }
        if (g.first_nid + count > 0x100) { count = 0x100 - g.first_nid; c->truncated = true; }
        for (uint32_t i = 0; i < count && !c->abandoned; ++i) {
            if (c->widget_count >= kMaxWidgets) { c->truncated = true; break; }
            Widget& w = c->widgets[c->widget_count++];
            w.nid = (uint8_t)(g.first_nid + i);
            w.group = (uint8_t)(c->group_count - 1);
            ReadWidget(wk, g, &w);
            ++g.widget_count;
        }
    }
    return c->valid;
}

const Widget* FindWidget(const Codec& c, uint8_t nid) {
    for (uint32_t i = 0; i < c.widget_count; ++i)
        if (c.widgets[i].nid == nid) return &c.widgets[i];
    return nullptr;
}

// ---------------------------------------------------------------- names

const char* WidgetTypeName(uint32_t type) {
    switch (type) {
        case kAudioOut:   return "audio-out";
        case kAudioIn:    return "audio-in";
        case kMixer:      return "mixer";
        case kSelector:   return "selector";
        case kPin:        return "pin";
        case kPower:      return "power";
        case kVolumeKnob: return "volume-knob";
        case kBeep:       return "beep";
        case kVendor:     return "vendor";
    }
    return "reserved";
}

const char* DefaultDeviceName(uint32_t cfg) {
    static const char* const names[16] = {
        "line-out", "speaker", "hp-out", "cd", "spdif-out", "digital-out", "modem-line", "modem-handset",
        "line-in", "aux", "mic-in", "telephony", "spdif-in", "digital-in", "reserved", "other",
    };
    return names[(cfg >> 20) & 0xF];
}

const char* ConnectivityName(uint32_t cfg) {
    static const char* const names[4] = {"jack", "none", "fixed", "jack+fixed"};
    return names[(cfg >> 30) & 0x3];
}

// ---------------------------------------------------------------- description

namespace {

class Line {
public:
    Line() { buf_[0] = 0; }
    Line& S(const char* s) { while (*s && len_ < kCap) buf_[len_++] = *s++; buf_[len_] = 0; return *this; }
    Line& C(char ch) { if (len_ < kCap) buf_[len_++] = ch; buf_[len_] = 0; return *this; }
    Line& U(uint32_t v) {
        char t[11]; int n = 0;
        do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (n) C(t[--n]);
        return *this;
    }
    Line& H(uint32_t v, int digits) {
        static const char k[] = "0123456789abcdef";
        S("0x");
        for (int i = digits - 1; i >= 0; --i) C(k[(v >> (4 * i)) & 0xF]);
        return *this;
    }
    const char* Str() const { return buf_; }
    bool Empty() const { return len_ == 0; }
private:
    static constexpr uint32_t kCap = 191;
    char buf_[kCap + 1];
    uint32_t len_ = 0;
};

void Rates(Line& l, uint32_t pcm) {
    static const uint32_t rates[12] = {8000, 11025, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000, 384000};
    static const uint32_t depths[5] = {8, 16, 20, 24, 32};
    bool first = true;
    for (int i = 0; i < 12; ++i)
        if (pcm & (1u << i)) { l.S(first ? " rates " : ",").U(rates[i]); first = false; }
    first = true;
    for (int i = 0; i < 5; ++i)
        if (pcm & (1u << (16 + i))) { l.S(first ? " bits " : ",").U(depths[i]); first = false; }
}

void Amp(Line& l, const char* name, uint32_t caps) {
    if (!caps) return;
    // steps 14:8 (+1), step size 22:16 in 0.25 dB, offset 6:0, mute 31
    l.S(" ").S(name).S("-amp ").U(((caps >> 8) & 0x7F) + 1).S(" steps");
    if (caps & 0x80000000u) l.S(" mute");
}

} // namespace

void DescribeCodec(const Codec& c, LineSink sink, void* ctx) {
    {
        Line l;
        l.S("codec ").U(c.address).S(": vendor ").H(c.vendor_id >> 16, 4).S(" device ").H(c.vendor_id & 0xFFFF, 4)
         .S(" rev ").H(c.revision, 8).S(", ").U(c.group_count).S(" function group(s), ")
         .U(c.widget_count).S(" widgets, ").U(c.commands).S(" commands");
        if (c.failures) l.S(", ").U(c.failures).S(" unanswered");
        if (c.abandoned) l.S(", ABANDONED");
        if (c.truncated) l.S(", truncated");
        sink(ctx, l.Str());
    }
    for (uint32_t gi = 0; gi < c.group_count; ++gi) {
        const FunctionGroup& g = c.groups[gi];
        Line l;
        l.S("  group ").H(g.nid, 2).S(g.type == 1 ? " audio" : g.type == 2 ? " modem" : " vendor")
         .S(", nodes ").H(g.first_nid, 2).S("+").U(g.node_count);
        if (g.type == 1) Rates(l, g.pcm);
        sink(ctx, l.Str());
        for (uint32_t i = 0; i < g.widget_count; ++i) {
            const Widget& w = c.widgets[g.widget_first + i];
            Line wl;
            wl.S("    ").H(w.nid, 2).S(" ").S(WidgetTypeName(w.type));
            wl.S(w.caps & WCAP_STEREO ? " stereo" : " mono");
            if (w.caps & WCAP_DIGITAL) wl.S(" digital");
            if (w.type == kAudioOut || w.type == kAudioIn) Rates(wl, w.pcm);
            if (w.type == kPin) {
                wl.S(" ").S(DefaultDeviceName(w.config_default)).S("/").S(ConnectivityName(w.config_default));
                wl.S(" [");
                if (w.pin_caps & PINCAP_OUTPUT) wl.S("out");
                if (w.pin_caps & PINCAP_INPUT) wl.S((w.pin_caps & PINCAP_OUTPUT) ? ",in" : "in");
                if (w.pin_caps & PINCAP_HP_DRIVE) wl.S(",hp");
                if (w.pin_caps & PINCAP_PRESENCE) wl.S(",detect");
                if (w.pin_caps & PINCAP_EAPD) wl.S(",eapd");
                wl.S("] cfg ").H(w.config_default, 8).S(" ctl ").H(w.pin_control, 2);
            }
            Amp(wl, "in", w.amp_in_caps);
            Amp(wl, "out", w.amp_out_caps);
            if (w.caps & WCAP_CONN_LIST) {
                wl.S(" <-");
                for (uint32_t k = 0; k < w.conn_count; ++k) {
                    wl.S(" ").H(w.conns[k], 2);
                    if (w.conn_count > 1 && w.type != kMixer && k == w.conn_select) wl.C('*');
                }
                if (w.flags & kWidgetConnTruncated) wl.S(" ... (").U(w.conn_list_len).S(" listed)");
                if (w.flags & kWidgetConnInvalid) wl.S(" (invalid entries skipped)");
            }
            if (w.caps & WCAP_POWER_CTRL) wl.S(" D").U(w.power_state);
            if (w.flags & kWidgetIncomplete) wl.S(" INCOMPLETE");
            sink(ctx, wl.Str());
        }
    }
}

}}}} // namespace
