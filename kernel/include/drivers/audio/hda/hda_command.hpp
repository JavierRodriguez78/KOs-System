#ifndef KOS_DRIVERS_AUDIO_HDA_COMMAND_HPP
#define KOS_DRIVERS_AUDIO_HDA_COMMAND_HPP

// Sending verbs to HDA codecs and getting their responses (#30).
//
// Two transports share one interface:
//  - CorbRirb: the command ring (CORB) and response ring (RIRB), filled by
//    DMA. This is the normal path.
//  - Immediate: the immediate command registers (ICOI/ICII/ICIS). It needs
//    no DMA but is optional in the specification. Used only when the rings
//    cannot be started or do not answer.
//
// Both send one command at a time and wait for its answer with a time limit,
// so a codec that never answers costs at most that limit. Correlation: the
// CORB path accepts only a solicited response from the codec the command was
// sent to. Unsolicited responses, responses from other codecs and late
// responses to commands that already timed out are counted and dropped.
// Callers must serialise calls (today: only the boot thread uses it).

#include <drivers/audio/hda/hda_controller.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

enum class CmdStatus {
    Ok,
    Timeout,    // no matching response within the time limit
    NotReady,   // the transport is not started (or failed)
};

const char* CmdStatusName(CmdStatus s);

struct CommandStats {
    uint32_t sent;
    uint32_t answered;
    uint32_t timeouts;
    uint32_t dropped_stale;     // late or from another codec
    uint32_t dropped_unsol;     // unsolicited responses
    uint32_t overruns;          // RIRB overrun reported by the controller
};

class CommandTransport {
public:
    // cmd is the complete 32-bit command: codec address in bits 31:28.
    virtual CmdStatus Send(uint32_t cmd, uint32_t* response) = 0;
    virtual const char* Name() const = 0;
    const CommandStats& Stats() const { return stats_; }
protected:
    constexpr CommandTransport() : stats_{0, 0, 0, 0, 0, 0} {}
    ~CommandTransport() {}
    CommandStats stats_;
};

// Memory the controller reads and writes by DMA: at least kDmaBytes,
// 128-byte aligned, physically contiguous.
struct DmaBuffer {
    void*     cpu;      // where the CPU sees it
    uint32_t  phys_lo;  // where the controller sees it
    uint32_t  phys_hi;
};
constexpr uint32_t kCorbBytes = 256 * 4;
constexpr uint32_t kRirbBytes = 256 * 8;
constexpr uint32_t kDmaBytes  = kCorbBytes + kRirbBytes;   // CORB, then RIRB

constexpr uint32_t kCommandTimeoutUs = 10000;    // per command
constexpr uint32_t kRingTimeoutUs    = 1000;     // ring pointer resets, DMA start/stop
constexpr uint32_t kResyncUs         = 1000;     // after a timeout, wait for stragglers

enum class RingResult {
    Ok,
    NoRingSize,         // CORBSIZE/RIRBSIZE support no size
    StopTimeout,        // the rings were running and did not stop
    CorbResetTimeout,   // CORBRP did not reset
    StartTimeout,       // the DMA engines did not report running
};
const char* RingResultName(RingResult r);

class CorbRirb final : public CommandTransport {
public:
    constexpr CorbRirb() : io_(nullptr), corb_(nullptr), rirb_(nullptr), corb_entries_(0),
                           rirb_entries_(0), corb_wp_(0), rirb_rp_(0), running_(false), resync_(false) {}
    // Program and start both rings. Interrupts stay off: responses are polled.
    RingResult Start(RegisterIo& io, const DmaBuffer& buf);
    // Stop both DMA engines (bounded wait). The transport is unusable after.
    void Stop();
    bool Running() const { return running_; }
    uint32_t CorbEntries() const { return corb_entries_; }
    uint32_t RirbEntries() const { return rirb_entries_; }

    CmdStatus Send(uint32_t cmd, uint32_t* response) override;
    const char* Name() const override { return "CORB/RIRB"; }

private:
    RegisterIo* io_;
    volatile uint32_t* corb_;
    volatile uint32_t* rirb_;   // pairs: response, extended response
    uint32_t corb_entries_, rirb_entries_;
    uint32_t corb_wp_, rirb_rp_;
    bool running_;
    bool resync_;               // a command timed out: drain stragglers first

    // Consume one new RIRB entry if there is one. True when one was read.
    bool NextResponse(uint32_t* resp, uint32_t* resp_ex);
    void Drain();
};

class Immediate final : public CommandTransport {
public:
    constexpr Immediate() : io_(nullptr) {}
    void Start(RegisterIo& io) { io_ = &io; }
    CmdStatus Send(uint32_t cmd, uint32_t* response) override;
    const char* Name() const override { return "immediate"; }
private:
    RegisterIo* io_;
};

}}}} // namespace

#endif
