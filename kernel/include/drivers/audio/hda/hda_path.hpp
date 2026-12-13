#ifndef KOS_DRIVERS_AUDIO_HDA_PATH_HPP
#define KOS_DRIVERS_AUDIO_HDA_PATH_HPP

// The PCM output path of an HDA codec (#31): choose an analog output pin,
// find a route from it to a DAC through mixers and selectors, and program
// that route: power, input selection, amplifiers, converter format.
//
// Nothing here knows node numbers of a particular codec: the route comes from
// the topology read by EnumerateCodec. Not every codec can be driven this way
// (codecs that need vendor verbs, or GPIO to power an amplifier, will not make
// sound); FindOutputPath explains, pin by pin, why none was usable.
//
// The route is left muted: amplifiers muted and the pin's output disabled.
// SetPathMuted(false) is for when a stream starts (#32).

#include <drivers/audio/hda/hda_codec.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

// Verbs that change state
namespace verb {
constexpr uint32_t SET_CONN_SELECT      = 0x701;
constexpr uint32_t SET_POWER_STATE      = 0x705;
constexpr uint32_t SET_CONVERTER_STREAM = 0x706;
constexpr uint32_t GET_CONVERTER_STREAM = 0xF06;
constexpr uint32_t SET_PIN_CONTROL      = 0x707;
constexpr uint32_t SET_EAPD_BTL         = 0x70C;
constexpr uint32_t GET_EAPD_BTL         = 0xF0C;
// 4-bit verbs with a 16-bit payload
constexpr uint32_t SET_CONVERTER_FORMAT = 0x2;
constexpr uint32_t SET_AMP_GAIN_MUTE    = 0x3;
constexpr uint32_t GET_CONVERTER_FORMAT = 0xA;
constexpr uint32_t GET_AMP_GAIN_MUTE    = 0xB;
}

constexpr uint32_t MakeVerb16(uint32_t codec, uint32_t nid, uint32_t verb4, uint32_t payload) {
    return (codec & 0xF) << 28 | (nid & 0xFF) << 20 | (verb4 & 0xF) << 16 | (payload & 0xFFFF);
}

// SET_AMP_GAIN_MUTE payload
constexpr uint32_t AMP_SET_OUTPUT = 1u << 15;
constexpr uint32_t AMP_SET_INPUT  = 1u << 14;
constexpr uint32_t AMP_SET_LEFT   = 1u << 13;
constexpr uint32_t AMP_SET_RIGHT  = 1u << 12;
constexpr uint32_t AMP_MUTE       = 1u << 7;
// GET_AMP_GAIN_MUTE payload
constexpr uint32_t AMP_GET_OUTPUT = 1u << 15;
constexpr uint32_t AMP_GET_LEFT   = 1u << 13;
// Amplifier capabilities
inline uint32_t AmpOffset(uint32_t caps) { return caps & 0x7F; }          // step of 0 dB
inline uint32_t AmpSteps(uint32_t caps) { return (caps >> 8) & 0x7F; }    // last step
constexpr uint32_t AMPCAP_MUTE = 1u << 31;

// Pin widget control
constexpr uint8_t PINCTL_OUT_EN = 0x40;
constexpr uint8_t PINCTL_HP_EN  = 0x80;
// EAPD/BTL
constexpr uint8_t EAPD_ENABLE   = 0x02;

// Converter format word (also SDnFMT): 48 or 44.1 kHz, 16-bit, stereo
constexpr uint16_t FMT_BASE_44K1 = 1u << 14;
constexpr uint16_t FMT_BITS_16   = 1u << 4;
inline uint16_t MakeFormat(uint32_t rate, uint32_t channels) {
    return (uint16_t)((rate == 44100 ? FMT_BASE_44K1 : 0) | FMT_BITS_16 | ((channels - 1) & 0xF));
}
// PCM parameter bits
constexpr uint32_t PCM_RATE_44100 = 1u << 5;
constexpr uint32_t PCM_RATE_48000 = 1u << 6;
constexpr uint32_t PCM_BITS_16    = 1u << 17;
constexpr uint32_t FORMATS_PCM    = 1u << 0;

constexpr uint32_t kMaxPathLen = 5;    // pin + up to 3 mixers/selectors + DAC

struct OutputPath {
    bool     valid;
    uint8_t  codec;             // codec address
    uint8_t  group;             // function group node
    uint8_t  length;            // widgets in nids
    uint8_t  nids[kMaxPathLen]; // nids[0] = pin ... nids[length-1] = DAC
    uint8_t  sel[kMaxPathLen];  // sel[i]: index in nids[i]'s connection list leading to nids[i+1]
    uint32_t rate;              // 48000, or 44100 when the DAC lacks 48 kHz
    uint16_t format;            // converter format word
    bool     can_mute;          // at least one amplifier on the route has a mute
    bool     pin_always_on;     // the codec ignores pin control (QEMU): only amps silence
    bool     muted;
    uint8_t Pin() const { return nids[0]; }
    uint8_t Dac() const { return nids[length - 1]; }
};

enum class PathResult {
    Ok,
    NoRoute,          // no usable analog output pin with a route to a usable DAC
    CommandFailed,    // the codec stopped answering while the route was set up
    CannotSilence,    // neither a mute nor the pin control silences the route
};
const char* PathResultName(PathResult r);

// Choose the output pin and route. Explains each rejected pin and DAC
// through sink (may be nullptr). Sends no commands.
PathResult FindOutputPath(const Codec& c, OutputPath* out, LineSink sink, void* ctx);

struct PathReport {
    PathResult result;
    uint32_t   commands;
    uint32_t   mismatches;      // values the codec did not keep (read back)
};

// Program the route found by FindOutputPath and leave it muted. Read-back
// mismatches are reported through sink as warnings; they do not fail the
// call, since some codecs (QEMU's) accept verbs they do not store. It fails
// with CannotSilence when the pin stays enabled and no amplifier on the
// route can mute: that route would play whatever the DAC holds.
PathReport ConfigurePath(CommandTransport& t, const Codec& c, OutputPath* p, LineSink sink, void* ctx);

// Mute (amplifiers muted, pin output off) or unmute (pin output on,
// amplifiers at 0 dB) the route.
CmdStatus SetPathMuted(CommandTransport& t, const Codec& c, OutputPath* p, bool muted);

// One-line description: "pin 0x03 line-out <- 0x02 dac, 48000 Hz ..."
void DescribePath(const Codec& c, const OutputPath& p, LineSink sink, void* ctx);

}}}} // namespace

#endif
