#ifndef KOS_DRIVERS_AUDIO_HDA_CONTROLLER_HPP
#define KOS_DRIVERS_AUDIO_HDA_CONTROLLER_HPP

// Reading the capabilities of an Intel HDA controller and resetting it.
//
// This part knows only registers and time: the kernel driver (hda_driver)
// gives it the mapped BAR0 and a microsecond clock, and the host tests
// (kernel/tests/hda) give it a simulated controller. Every wait is bounded:
// a controller that never answers makes the call fail after its timeout,
// never hang.

#include <drivers/audio/hda/hda_regs.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

// Access to the register block and to time.
class RegisterIo {
public:
    virtual uint8_t  Read8(uint32_t offset) = 0;
    virtual uint16_t Read16(uint32_t offset) = 0;
    virtual uint32_t Read32(uint32_t offset) = 0;
    virtual void     Write8(uint32_t offset, uint8_t value) = 0;
    virtual void     Write16(uint32_t offset, uint16_t value) = 0;
    virtual void     Write32(uint32_t offset, uint32_t value) = 0;
    // Monotonic microseconds (wraps after 71 minutes: only differences count)
    virtual uint32_t NowUs() = 0;
protected:
    ~RegisterIo() {}
};

struct Capabilities {
    uint16_t gcap;
    uint8_t  version_major;
    uint8_t  version_minor;
    uint32_t output_streams;
    uint32_t input_streams;
    uint32_t bidir_streams;
    uint32_t sdo_lines;        // serial data out signals: 1, 2 or 4
    bool     addr64;
    uint16_t output_payload;   // words per frame the link can carry out
    uint16_t input_payload;
    uint32_t StreamCount() const { return output_streams + input_streams + bidir_streams; }
};

// Timeouts, in microseconds
constexpr uint32_t kStopDmaTimeoutUs    = 10000;   // DMA engines report stopped
constexpr uint32_t kEnterResetTimeoutUs = 100000;  // CRST reads 0
constexpr uint32_t kLeaveResetTimeoutUs = 100000;  // CRST reads 1
constexpr uint32_t kResetHoldUs         = 100;     // CRST held at 0 (spec: >= 100 us)
constexpr uint32_t kCodecWakeUs         = 1000;    // codecs report in (spec: >= 521 us)

enum class ResetResult {
    Ok,
    BadVersion,         // not a version 1.x HDA register block (or no device answers)
    StopDmaTimeout,     // a DMA engine kept running
    EnterResetTimeout,  // CRST never read 0
    LeaveResetTimeout,  // CRST never read 1
};

struct ResetReport {
    ResetResult result;
    uint16_t    codec_mask;     // STATESTS after the reset: bit n = codec at address n
    uint32_t    enter_us;       // time to enter reset
    uint32_t    leave_us;       // time to leave reset
    uint32_t    total_us;       // whole reset, waits included
};

const char* ResultName(ResetResult r);

// Read GCAP, the version and payloads. Changes nothing.
Capabilities ReadCapabilities(RegisterIo& io);

// Put the controller in a known state: stop every DMA engine, disable its
// interrupts, cycle CRST (reset, then out of reset), wait for codecs to
// report in and read which are present (STATESTS, then cleared). The codecs
// themselves and the DMA engines are not touched further. On failure the
// controller is left as MakeSafe() leaves it.
ResetReport Reset(RegisterIo& io, const Capabilities& caps);

// Safe state for a controller that is not (or no longer) used: DMA engines
// stopped, interrupts disabled, held in reset. Does not wait for anything.
void MakeSafe(RegisterIo& io, const Capabilities& caps);

}}}} // namespace

#endif
