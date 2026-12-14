// HDA output stream by DMA (see hda_stream.hpp). No kernel dependencies:
// the host tests build this file too.

#include <drivers/audio/hda/hda_stream.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

namespace {

void Zero(void* p, uint32_t n) {
    volatile uint8_t* b = static_cast<volatile uint8_t*>(p);
    while (n--) *b++ = 0;
}

void Copy(void* dst, const void* src, uint32_t n) {
    volatile uint8_t* d = static_cast<volatile uint8_t*>(dst);
    const uint8_t* s = static_cast<const uint8_t*>(src);
    while (n--) *d++ = *s++;
}

template <typename Cond>
bool WaitUntil(RegisterIo& io, uint32_t timeout_us, Cond cond) {
    const uint32_t start = io.NowUs();
    for (;;) {
        if (cond()) return true;
        if (io.NowUs() - start > timeout_us) return cond();
    }
}

class Locked {
public:
    explicit Locked(StreamLock& l) : l_(l), s_(l.Lock()) {}
    ~Locked() { l_.Unlock(s_); }
private:
    StreamLock& l_;
    uint32_t s_;
};

} // namespace

const char* StopResultName(StopResult r) {
    switch (r) {
        case StopResult::Stopped:        return "stopped";
        case StopResult::StoppedByReset: return "stopped by a stream reset";
        case StopResult::NotStopped:     return "DMA did not stop: ring kept allocated";
    }
    return "?";
}

bool OutputStream::ResetDescriptor() {
    RegisterIo& io = *io_;
    io.Write8(sd_ + SD_CTL, (uint8_t)(io.Read8(sd_ + SD_CTL) & ~SDCTL_RUN));
    io.Write8(sd_ + SD_CTL, SDCTL_SRST);
    WaitUntil(io, kStreamResetTimeoutUs, [&] { return (io.Read8(sd_ + SD_CTL) & SDCTL_SRST) != 0; });
    io.Write8(sd_ + SD_CTL, 0);
    return WaitUntil(io, kStreamResetTimeoutUs, [&] { return (io.Read8(sd_ + SD_CTL) & SDCTL_SRST) == 0; });
}

void OutputStream::FreePages() {
    for (uint32_t i = 0; i < kMaxPeriods; ++i)
        if (pages_[i].cpu) { alloc_->Free(pages_[i]); pages_[i] = DmaPage{nullptr, 0}; }
    if (bdl_.cpu) { alloc_->Free(bdl_); bdl_ = DmaPage{nullptr, 0}; }
}

bool OutputStream::Open(RegisterIo& io, DmaAllocator& alloc, StreamLock& lock, const StreamConfig& cfg) {
    if (state_ != StreamState::Closed) return false;
    if (cfg.periods < kMinPeriods || cfg.periods > kMaxPeriods || cfg.tag == 0 || cfg.tag > 15 ||
        cfg.sd_index >= kMaxStreams)
        return false;
    io_ = &io; alloc_ = &alloc; lock_ = &lock; cfg_ = cfg;
    sd_ = SdOffset(cfg.sd_index);
    quarantined_ = false;
    period_bytes_ = kPeriodFrames * kFrameBytes;
    ring_bytes_ = period_bytes_ * cfg.periods;

    if (!alloc.Alloc(&bdl_)) { bdl_ = DmaPage{nullptr, 0}; return false; }
    for (uint32_t i = 0; i < cfg.periods; ++i) {
        if (!alloc.Alloc(&pages_[i])) { pages_[i] = DmaPage{nullptr, 0}; FreePages(); return false; }
        Zero(pages_[i].cpu, kPageBytes);
    }
    Zero(bdl_.cpu, kPageBytes);
    volatile uint32_t* bdl = static_cast<volatile uint32_t*>(bdl_.cpu);
    for (uint32_t i = 0; i < cfg.periods; ++i) {
        bdl[i * 4 + 0] = pages_[i].phys;
        bdl[i * 4 + 1] = 0;
        bdl[i * 4 + 2] = period_bytes_;
        bdl[i * 4 + 3] = BDL_IOC;
    }

    if (!ResetDescriptor()) { FreePages(); return false; }
    io.Write32(sd_ + SD_BDPL, bdl_.phys);
    io.Write32(sd_ + SD_BDPU, 0);
    io.Write32(sd_ + SD_CBL, ring_bytes_);
    io.Write16(sd_ + SD_LVI, (uint16_t)(cfg.periods - 1));
    io.Write16(sd_ + SD_FMT, cfg.format);
    io.Write8(sd_ + SD_CTL2, (uint8_t)(cfg.tag << 4));
    io.Write8(sd_ + SD_STS, SDSTS_BCIS | SDSTS_FIFOE | SDSTS_DESE);
    // Valid once the format is set. Rounded up to whole frames; an absurd
    // value is capped so a period still holds room to write.
    fifo_bytes_ = io.Read16(sd_ + SD_FIFOS);
    fifo_bytes_ = (fifo_bytes_ + kFrameBytes - 1) / kFrameBytes * kFrameBytes;
    if (fifo_bytes_ > period_bytes_ / 2) fifo_bytes_ = period_bytes_ / 2;

    written_ = played_ = cleared_periods_ = 0;
    last_lpib_ = 0;
    eod_ = false;
    starving_ = false;
    skip_end_ = 0;
    stats_ = StreamStats{0, 0, 0, 0, 0, 0, 0, 0, 0};
    state_ = StreamState::Ready;
    return true;
}

bool OutputStream::Start() {
    Locked g(*lock_);
    if (state_ != StreamState::Ready) return false;
    RegisterIo& io = *io_;
    io.Write32(INTCTL, io.Read32(INTCTL) | INTCTL_GIE | (1u << cfg_.sd_index));
    io.Write8(sd_ + SD_CTL, SDCTL_RUN | SDCTL_IOCE | SDCTL_FEIE | SDCTL_DEIE);
    state_ = StreamState::Running;
    return true;
}

uint64_t OutputStream::WriteLimitLocked() const {
    // Up to the slot being played, one ring ahead: every slot before it is
    // cleared, and the playing one is excluded for the next lap.
    return (played_ / period_bytes_) * period_bytes_ + ring_bytes_;
}

void OutputStream::UpdateLocked() {
    if (state_ != StreamState::Running) return;
    const uint32_t lpib = io_->Read32(sd_ + SD_LPIB);
    if (lpib >= ring_bytes_) return;                   // not a position in this ring
    played_ += (lpib + ring_bytes_ - last_lpib_) % ring_bytes_;
    last_lpib_ = lpib;

    // Clear every period the controller has finished with
    // (LPIB moves less than a ring between updates: at most every slot once)
    const uint64_t done = played_ / period_bytes_;
    while (cleared_periods_ < done) {
        Zero(pages_[cleared_periods_ % cfg_.periods].cpu, period_bytes_);
        ++cleared_periods_;
    }
    // Writer behind what the controller has fetched: silence went out.
    // Resume at the first period boundary the FIFO has not reached, so the
    // samples are neither lost in the FIFO nor played late forever.
    const uint64_t fetched = played_ + fifo_bytes_;
    if (written_ < fetched && !eod_) {
        if (!starving_) {
            ++stats_.underruns;
            if (!stats_.first_underrun) stats_.first_underrun = played_ / kFrameBytes;
            starving_ = true;
        }
        const uint64_t resume = (fetched / period_bytes_ + 1) * period_bytes_;
        stats_.skipped_frames += (resume - written_) / kFrameBytes;
        written_ = resume;
        skip_end_ = resume;
    }
}

void OutputStream::Poll() {
    if (!lock_) return;
    Locked g(*lock_);
    UpdateLocked();
}

void OutputStream::EndOfData() {
    if (!lock_) return;
    Locked g(*lock_);
    UpdateLocked();
    eod_ = true;
}

bool OutputStream::Drained() {
    if (!lock_) return true;
    Locked g(*lock_);
    UpdateLocked();
    return eod_ && played_ >= written_;
}

uint32_t OutputStream::FreeFrames() {
    if (!lock_) return 0;
    Locked g(*lock_);
    UpdateLocked();
    if (state_ != StreamState::Ready && state_ != StreamState::Running) return 0;
    const uint64_t limit = WriteLimitLocked();
    return limit > written_ ? (uint32_t)((limit - written_) / kFrameBytes) : 0;
}

uint32_t OutputStream::QueuedFrames() {
    if (!lock_) return 0;
    Locked g(*lock_);
    UpdateLocked();
    return written_ > played_ ? (uint32_t)((written_ - played_) / kFrameBytes) : 0;
}

uint32_t OutputStream::UnplayedFrames() {
    if (!lock_) return 0;
    Locked g(*lock_);
    UpdateLocked();
    // Data before the last gap has all been played; from skip_end_ on it is data
    const uint64_t from = played_ > skip_end_ ? played_ : skip_end_;
    return written_ > from ? (uint32_t)((written_ - from) / kFrameBytes) : 0;
}

uint32_t OutputStream::Rewind(uint32_t keep_frames, uint32_t max_frames) {
    if (!lock_) return 0;
    Locked g(*lock_);
    UpdateLocked();
    if (state_ != StreamState::Ready && state_ != StreamState::Running) return 0;
    // Never before data the controller may have fetched, nor before a gap
    uint64_t floor = state_ == StreamState::Running ? played_ + fifo_bytes_ : 0;
    floor = (floor + kFrameBytes - 1) / kFrameBytes * kFrameBytes;
    if (floor < skip_end_) floor = skip_end_;
    floor += (uint64_t)keep_frames * kFrameBytes;
    if (written_ <= floor) return 0;
    uint64_t n = (written_ - floor) / kFrameBytes;
    if (n > max_frames) n = max_frames;
    uint32_t left = (uint32_t)n * kFrameBytes;
    written_ -= left;
    uint64_t at = written_;
    while (left) {
        const uint32_t off = (uint32_t)(at % ring_bytes_);
        const uint32_t slot = off / period_bytes_, in = off % period_bytes_;
        uint32_t chunk = period_bytes_ - in;
        if (chunk > left) chunk = left;
        Zero(static_cast<uint8_t*>(pages_[slot].cpu) + in, chunk);
        at += chunk; left -= chunk;
    }
    return (uint32_t)n;
}

uint32_t OutputStream::Write(const int16_t* samples, uint32_t frames) {
    if (!lock_) return 0;
    Locked g(*lock_);
    UpdateLocked();
    if (state_ != StreamState::Ready && state_ != StreamState::Running) return 0;
    if (frames && eod_) {
        // More data after the end: play on, past what the FIFO has taken
        eod_ = false;
        const uint64_t fetched = state_ == StreamState::Running ? played_ + fifo_bytes_ : 0;
        if (written_ < fetched) {
            const uint64_t resume = (fetched / period_bytes_ + 1) * period_bytes_;
            stats_.skipped_frames += (resume - written_) / kFrameBytes;
            written_ = resume;
            skip_end_ = resume;
        }
    }
    const uint64_t limit = WriteLimitLocked();
    uint64_t room = limit > written_ ? (limit - written_) / kFrameBytes : 0;
    uint32_t n = frames < room ? frames : (uint32_t)room;
    uint32_t left = n * kFrameBytes;
    const uint8_t* src = reinterpret_cast<const uint8_t*>(samples);
    while (left) {
        const uint32_t off = (uint32_t)(written_ % ring_bytes_);
        const uint32_t slot = off / period_bytes_, in = off % period_bytes_;
        uint32_t chunk = period_bytes_ - in;
        if (chunk > left) chunk = left;
        Copy(static_cast<uint8_t*>(pages_[slot].cpu) + in, src, chunk);
        src += chunk; left -= chunk; written_ += chunk;
    }
    if (n) starving_ = false;
    return n;
}

bool OutputStream::HandleInterrupt() {
    if (!lock_ || state_ == StreamState::Closed) return false;
    Locked g(*lock_);
    RegisterIo& io = *io_;
    const uint8_t sts = io.Read8(sd_ + SD_STS) & (SDSTS_BCIS | SDSTS_FIFOE | SDSTS_DESE);
    if (!sts) return false;
    io.Write8(sd_ + SD_STS, sts);                      // acknowledge (write 1 to clear)
    ++stats_.irqs;
    if (sts & SDSTS_FIFOE) ++stats_.fifo_errors;
    UpdateLocked();
    if (sts & SDSTS_DESE) {
        // The controller cannot follow the BDL: stop it, the writer sees Error
        ++stats_.desc_errors;
        io.Write8(sd_ + SD_CTL, (uint8_t)(io.Read8(sd_ + SD_CTL) & ~SDCTL_RUN));
        state_ = StreamState::Error;
    }
    return true;
}

StopResult OutputStream::Stop() {
    if (!lock_ || state_ == StreamState::Closed) return StopResult::Stopped;
    RegisterIo& io = *io_;
    {
        Locked g(*lock_);
        UpdateLocked();
        io.Write8(sd_ + SD_CTL, (uint8_t)(io.Read8(sd_ + SD_CTL) & ~(SDCTL_RUN | SDCTL_IOCE | SDCTL_FEIE | SDCTL_DEIE)));
        io.Write32(INTCTL, io.Read32(INTCTL) & ~(1u << cfg_.sd_index));
        state_ = StreamState::Stopped;
    }
    StopResult r = StopResult::Stopped;
    if (!WaitUntil(io, kStreamStopTimeoutUs, [&] { return (io.Read8(sd_ + SD_CTL) & SDCTL_RUN) == 0; })) {
        // A stream reset stops the engine on controllers that ignore RUN
        io.Write8(sd_ + SD_CTL, SDCTL_SRST);
        WaitUntil(io, kStreamResetTimeoutUs, [&] { return (io.Read8(sd_ + SD_CTL) & SDCTL_SRST) != 0; });
        io.Write8(sd_ + SD_CTL, 0);
        WaitUntil(io, kStreamResetTimeoutUs, [&] { return (io.Read8(sd_ + SD_CTL) & SDCTL_SRST) == 0; });
        r = (io.Read8(sd_ + SD_CTL) & SDCTL_RUN) == 0 ? StopResult::StoppedByReset : StopResult::NotStopped;
    }
    io.Write8(sd_ + SD_STS, SDSTS_BCIS | SDSTS_FIFOE | SDSTS_DESE);
    if (r == StopResult::NotStopped) quarantined_ = true;
    return r;
}

StopResult OutputStream::Close() {
    if (state_ == StreamState::Closed) return StopResult::Stopped;
    StopResult r = StopResult::Stopped;
    if (state_ != StreamState::Stopped || quarantined_) r = Stop();
    // Never free memory the controller may still be reading
    if (!quarantined_) FreePages();
    state_ = StreamState::Closed;
    return r;
}

StreamStats OutputStream::Stats() {
    if (!lock_) return stats_;
    Locked g(*lock_);
    UpdateLocked();
    StreamStats s = stats_;
    s.written_frames = written_ / kFrameBytes - stats_.skipped_frames;
    s.played_frames = played_ / kFrameBytes;
    s.wraps = ring_bytes_ ? (uint32_t)(played_ / ring_bytes_) : 0;
    return s;
}

}}}} // namespace
