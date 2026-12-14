#ifndef KOS_DRIVERS_AUDIO_HDA_STREAM_HPP
#define KOS_DRIVERS_AUDIO_HDA_STREAM_HPP

// One HDA output stream played by DMA (#32).
//
// The ring: a buffer descriptor list (BDL) of `periods` entries, each one a
// 4 KiB page holding period_frames frames (S16LE stereo: 1024 frames). Each
// entry raises an interrupt (IOC) when the controller has fetched it.
//
// Positions are absolute byte counts since Start: written_ (by the writer)
// and played_ (from SDnLPIB). A period is cleared to silence as soon as the
// controller has finished with it, before the writer may reuse its slot. So:
//  - when the writer falls behind (underrun), the controller plays silence,
//    never stale samples; the underrun is counted and the writer skips to
//    the next period boundary, so the delay does not keep growing;
//  - the writer can only fill slots that are cleared and not being played.
//
// Update() turns SDnLPIB into played_ and clears finished periods. It runs
// in the IRQ handler and in the writer's polls, under the stream's lock; it
// does no mixing and allocates nothing. Stop() confirms the DMA engine is
// stopped before Close() frees the pages; pages of an engine that cannot be
// stopped are never freed.
//
// No kernel dependencies: memory, lock and registers come through
// interfaces, so the host tests drive it against a simulated controller.

#include <drivers/audio/hda/hda_controller.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

using kos::common::uint64_t;
using kos::common::int16_t;

// Stream descriptor registers (offsets in the descriptor)
constexpr uint32_t SD_CTL2  = 0x02;   // 8: stream tag 7:4 (third byte of SDnCTL)
constexpr uint32_t SD_LPIB  = 0x04;   // 32: link position in buffer (bytes)
constexpr uint32_t SD_CBL   = 0x08;   // 32: cyclic buffer length (bytes)
constexpr uint32_t SD_LVI   = 0x0C;   // 16: last valid BDL index
constexpr uint32_t SD_FIFOS = 0x10;   // 16
constexpr uint32_t SD_FMT   = 0x12;   // 16: stream format (as the converter's)
constexpr uint32_t SD_BDPL  = 0x18;   // 32: BDL address, low (128-byte aligned)
constexpr uint32_t SD_BDPU  = 0x1C;   // 32: BDL address, high
constexpr uint8_t  SDCTL_IOCE = 0x04; // interrupt on completion
constexpr uint8_t  SDCTL_FEIE = 0x08; // FIFO error interrupt
constexpr uint8_t  SDCTL_DEIE = 0x10; // descriptor error interrupt
constexpr uint8_t  SDSTS_BCIS = 0x04; // buffer completion
constexpr uint8_t  SDSTS_FIFOE = 0x08;
constexpr uint8_t  SDSTS_DESE = 0x10;
constexpr uint32_t INTCTL_GIE = 1u << 31;
constexpr uint32_t BDL_IOC = 1u;      // BDL entry flags: interrupt on completion

constexpr uint32_t kPageBytes    = 4096;
constexpr uint32_t kFrameBytes   = 4;                        // S16LE stereo
constexpr uint32_t kPeriodFrames = kPageBytes / kFrameBytes; // one page per period
constexpr uint32_t kMinPeriods   = 2;
constexpr uint32_t kMaxPeriods   = 32;                       // BDL entries used (spec: up to 256)

constexpr uint32_t kStreamResetTimeoutUs = 1000;
constexpr uint32_t kStreamStopTimeoutUs  = 10000;

// 4 KiB pages the controller can reach: 4 KiB-aligned, so physically
// contiguous and 128-byte aligned.
struct DmaPage {
    void*    cpu;
    uint32_t phys;
};
class DmaAllocator {
public:
    virtual bool Alloc(DmaPage* page) = 0;
    virtual void Free(const DmaPage& page) = 0;
protected:
    ~DmaAllocator() {}
};

// Mutual exclusion between the IRQ handler and the writer
class StreamLock {
public:
    virtual uint32_t Lock() = 0;
    virtual void Unlock(uint32_t state) = 0;
protected:
    ~StreamLock() {}
};

struct StreamConfig {
    uint32_t sd_index;      // stream descriptor: input streams come first, then output
    uint8_t  tag;           // stream tag 1..15 (the codec's converter listens for it)
    uint16_t format;        // SDnFMT, same word as the converter's format
    uint32_t periods;       // kMinPeriods..kMaxPeriods
};

// Closed -> Open -> Ready (writes prefill) -> Start -> Running -> Stop ->
// Stopped -> Close -> Closed. A descriptor error moves Running to Error
// (the engine is stopped). A stream is not restarted: Close and Open again.
enum class StreamState { Closed, Ready, Running, Stopped, Error };

enum class StopResult {
    Stopped,        // RUN read back 0
    StoppedByReset, // only a stream reset stopped it
    NotStopped,     // still running: its pages are kept forever
};
const char* StopResultName(StopResult r);

struct StreamStats {
    uint64_t written_frames;    // frames the writer handed over
    uint64_t played_frames;     // frames the controller has fetched (silence included)
    uint64_t skipped_frames;    // silence played instead of late data
    uint64_t first_underrun;    // played frame where the first underrun was seen (0: none)
    uint32_t wraps;             // times the controller went round the ring
    uint32_t underruns;         // times the writer fell behind (one per gap)
    uint32_t irqs;              // interrupts for this stream
    uint32_t fifo_errors;
    uint32_t desc_errors;
};

class OutputStream {
public:
    constexpr OutputStream() : io_(nullptr), alloc_(nullptr), lock_(nullptr), cfg_{0, 0, 0, 0}, sd_(0),
        state_(StreamState::Closed), bdl_{nullptr, 0}, pages_{}, period_bytes_(0), ring_bytes_(0), fifo_bytes_(0),
        written_(0), played_(0), cleared_periods_(0), last_lpib_(0), stats_{0, 0, 0, 0, 0, 0, 0, 0, 0},
        quarantined_(false), eod_(false), starving_(false), skip_end_(0) {}

    // Allocate the ring, reset the descriptor and program it. Not running.
    bool Open(RegisterIo& io, DmaAllocator& alloc, StreamLock& lock, const StreamConfig& cfg);
    // Set RUN with completion and error interrupts; INTCTL enables the stream.
    bool Start();
    // Copy up to `frames` frames into the ring; returns how many were taken.
    // Never blocks.
    uint32_t Write(const int16_t* samples, uint32_t frames);
    // Frames that Write would take now / frames queued and not yet played
    uint32_t FreeFrames();
    uint32_t QueuedFrames();
    // Frames of written data (not underrun silence) not played yet
    uint32_t UnplayedFrames();
    // Bring played_ up to date from LPIB (also clears finished periods)
    void Poll();
    // No more data will come for now: running out is the end, not an
    // underrun. A later Write cancels it and plays on (after the silence the
    // FIFO already took, if the end was reached).
    void EndOfData();
    // EndOfData was called and everything written has been played
    bool Drained();
    // Take back up to `max_frames` of the newest written data that the
    // controller has not fetched, keeping the first `keep_frames` past what
    // it has fetched (they may be on their way before the caller writes
    // again). The slots taken back are cleared to silence and the next Write
    // goes there. Returns the frames taken back. For the mixer (#35): it
    // rewrites what is not heard yet when a stream stops, starts or changes
    // volume.
    uint32_t Rewind(uint32_t keep_frames, uint32_t max_frames);
    // IRQ: true if this stream raised it (status acknowledged, progress updated)
    bool HandleInterrupt();
    // Stop the DMA engine and confirm it; then the controller no longer reads the ring
    StopResult Stop();
    // Stop if needed and free the ring, unless the engine could not be stopped
    StopResult Close();

    StreamState State() const { return state_; }
    StreamStats Stats();
    bool Quarantined() const { return quarantined_; }
    uint32_t PeriodFrames() const { return kPeriodFrames; }
    uint32_t RingFrames() const { return ring_bytes_ / kFrameBytes; }

private:
    RegisterIo* io_;
    DmaAllocator* alloc_;
    StreamLock* lock_;
    StreamConfig cfg_;
    uint32_t sd_;               // register offset of the descriptor
    StreamState state_;
    DmaPage bdl_;
    DmaPage pages_[kMaxPeriods];
    uint32_t period_bytes_, ring_bytes_;
    // The controller fetches up to this far past LPIB (SD_FIFOS): bytes there
    // are already on their way, so writing them is too late.
    uint32_t fifo_bytes_;
    uint64_t written_;          // bytes handed over by the writer (absolute)
    uint64_t played_;           // bytes the controller has fetched (absolute)
    uint64_t cleared_periods_;  // periods cleared after being played
    uint32_t last_lpib_;
    StreamStats stats_;
    bool quarantined_;
    bool eod_;                  // EndOfData: no underruns, no more writes
    bool starving_;             // in an underrun gap: counted once until data comes
    uint64_t skip_end_;         // where data resumed after the last gap (silence before it)

    void UpdateLocked();        // caller holds the lock
    uint64_t WriteLimitLocked() const;
    bool ResetDescriptor();
    void FreePages();
};

}}}} // namespace

#endif
