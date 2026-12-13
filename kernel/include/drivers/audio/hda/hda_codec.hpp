#ifndef KOS_DRIVERS_AUDIO_HDA_CODEC_HPP
#define KOS_DRIVERS_AUDIO_HDA_CODEC_HPP

// Enumerating HDA codecs (#30): function groups, converters, mixers,
// selectors, pins and their connections. Only GET verbs are sent, so walking
// a codec changes nothing in it. Every count read from the codec is bounded
// before it is used: a codec that answers nonsense yields a truncated
// topology and a diagnostic, never an endless walk.

#include <drivers/audio/hda/hda_command.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

// 12-bit verbs (8-bit payload)
namespace verb {
constexpr uint32_t GET_PARAMETER      = 0xF00;
constexpr uint32_t GET_CONN_SELECT    = 0xF01;
constexpr uint32_t GET_CONN_LIST      = 0xF02;
constexpr uint32_t GET_POWER_STATE    = 0xF05;
constexpr uint32_t GET_PIN_CONTROL    = 0xF07;
constexpr uint32_t GET_CONFIG_DEFAULT = 0xF1C;
}

// GET_PARAMETER ids
namespace param {
constexpr uint32_t VENDOR_ID      = 0x00;
constexpr uint32_t REVISION_ID    = 0x02;
constexpr uint32_t NODE_COUNT     = 0x04;  // first node 23:16, count 7:0
constexpr uint32_t FG_TYPE        = 0x05;
constexpr uint32_t AFG_CAP        = 0x08;
constexpr uint32_t WIDGET_CAP     = 0x09;
constexpr uint32_t PCM            = 0x0A;
constexpr uint32_t STREAM_FORMATS = 0x0B;
constexpr uint32_t PIN_CAP        = 0x0C;
constexpr uint32_t AMP_IN_CAP     = 0x0D;
constexpr uint32_t CONN_LIST_LEN  = 0x0E;
constexpr uint32_t POWER_STATES   = 0x0F;
constexpr uint32_t AMP_OUT_CAP    = 0x12;
}

constexpr uint32_t MakeVerb(uint32_t codec, uint32_t nid, uint32_t verb12, uint32_t payload) {
    return (codec & 0xF) << 28 | (nid & 0xFF) << 20 | (verb12 & 0xFFF) << 8 | (payload & 0xFF);
}

// Widget capabilities (parameter 0x09)
constexpr uint32_t WCAP_STEREO     = 1u << 0;
constexpr uint32_t WCAP_IN_AMP     = 1u << 1;
constexpr uint32_t WCAP_OUT_AMP    = 1u << 2;
constexpr uint32_t WCAP_AMP_OVRD   = 1u << 3;
constexpr uint32_t WCAP_FORMAT_OVRD = 1u << 4;
constexpr uint32_t WCAP_UNSOL      = 1u << 7;
constexpr uint32_t WCAP_CONN_LIST  = 1u << 8;
constexpr uint32_t WCAP_DIGITAL    = 1u << 9;
constexpr uint32_t WCAP_POWER_CTRL = 1u << 10;
inline uint32_t WcapType(uint32_t caps) { return (caps >> 20) & 0xF; }

// Pin capabilities (parameter 0x0C)
constexpr uint32_t PINCAP_PRESENCE = 1u << 2;
constexpr uint32_t PINCAP_HP_DRIVE = 1u << 3;
constexpr uint32_t PINCAP_OUTPUT   = 1u << 4;
constexpr uint32_t PINCAP_INPUT    = 1u << 5;
constexpr uint32_t PINCAP_EAPD     = 1u << 16;

enum WidgetType : uint8_t {
    kAudioOut = 0x0, kAudioIn = 0x1, kMixer = 0x2, kSelector = 0x3, kPin = 0x4,
    kPower = 0x5, kVolumeKnob = 0x6, kBeep = 0x7, kVendor = 0xF,
};

// Limits on what is kept (and walked)
constexpr uint32_t kMaxCodecs      = 4;    // codecs kept per controller
constexpr uint32_t kMaxGroups      = 2;    // function groups per codec
constexpr uint32_t kMaxWidgets     = 64;   // widgets per codec, all groups together
constexpr uint32_t kMaxConnections = 16;   // connection list entries kept per widget
constexpr uint32_t kMaxConnListLen = 64;   // entries read from a list (longer ones are invalid here)
constexpr uint32_t kMaxFailures    = 3;    // unanswered commands before a codec is abandoned

struct Widget {
    uint8_t  nid;
    uint8_t  type;              // WidgetType
    uint8_t  group;             // index into Codec::groups
    uint8_t  conn_count;        // entries kept in conns
    uint8_t  conn_select;       // GET_CONN_SELECT (index into conns)
    uint8_t  pin_control;       // GET_PIN_CONTROL (pins only)
    uint8_t  power_state;       // GET_POWER_STATE, actual state (bits 7:4)
    uint8_t  flags;             // kWidget* below
    uint32_t caps;              // widget capabilities
    uint32_t pin_caps;          // pins only
    uint32_t config_default;    // pins only
    uint32_t pcm;               // converters: own (format override) or the group's
    uint32_t formats;
    uint32_t amp_in_caps;       // own (amp override) or the group's
    uint32_t amp_out_caps;
    uint32_t conn_list_len;     // length the widget reports (may exceed conn_count)
    uint8_t  conns[kMaxConnections];
};
constexpr uint8_t kWidgetConnTruncated = 0x01;  // more connections than kept
constexpr uint8_t kWidgetConnInvalid   = 0x02;  // a range or entry made no sense
constexpr uint8_t kWidgetIncomplete    = 0x04;  // a command for this widget failed

struct FunctionGroup {
    uint8_t  nid;
    uint8_t  type;              // 1 audio, 2 modem, else vendor
    uint8_t  first_nid;
    uint8_t  node_count;        // as reported
    uint8_t  widget_first;      // index into Codec::widgets
    uint8_t  widget_count;      // widgets kept
    uint32_t caps;              // AFG capabilities
    uint32_t pcm, formats, amp_in_caps, amp_out_caps, power_states;
};

struct Codec {
    uint8_t  address;
    bool     valid;             // answered with a plausible vendor id
    bool     abandoned;         // kMaxFailures commands went unanswered
    bool     truncated;         // nodes or groups beyond the limits were skipped
    uint32_t vendor_id;         // vendor 31:16, device 15:0
    uint32_t revision;
    uint8_t  first_group_nid, group_nodes;  // as reported by the root node
    uint8_t  group_count;
    uint8_t  widget_count;
    uint32_t commands;          // commands sent for this codec
    uint32_t failures;          // of those, unanswered
    FunctionGroup groups[kMaxGroups];
    Widget   widgets[kMaxWidgets];
};

// Walk the codec at `address`. Returns out->valid.
bool EnumerateCodec(CommandTransport& t, uint8_t address, Codec* out);

const Widget* FindWidget(const Codec& c, uint8_t nid);

// Names for the dump
const char* WidgetTypeName(uint32_t type);
const char* DefaultDeviceName(uint32_t config_default);
const char* ConnectivityName(uint32_t config_default);

// Text description, one line at a time. The same codec always gives the
// same text.
using LineSink = void (*)(void* ctx, const char* line);
void DescribeCodec(const Codec& c, LineSink sink, void* ctx);

}}}} // namespace

#endif
