// HDA command transports (see hda_command.hpp). No kernel dependencies: the
// host tests build this file too.

#include <drivers/audio/hda/hda_command.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

namespace {

template <typename Cond>
bool WaitUntil(RegisterIo& io, uint32_t timeout_us, Cond cond) {
    const uint32_t start = io.NowUs();
    for (;;) {
        if (cond()) return true;
        if (io.NowUs() - start > timeout_us) return cond();
    }
}

// Pick the largest ring the controller supports. Returns entries, 0 if none.
uint32_t ChooseSize(RegisterIo& io, uint32_t reg) {
    const uint8_t v = io.Read8(reg);
    uint8_t sel; uint32_t entries;
    if (v & RINGSIZE_CAP_256)     { sel = RINGSIZE_SEL_256; entries = 256; }
    else if (v & RINGSIZE_CAP_16) { sel = RINGSIZE_SEL_16;  entries = 16; }
    else if (v & RINGSIZE_CAP_2)  { sel = RINGSIZE_SEL_2;   entries = 2; }
    else return 0;
    io.Write8(reg, (uint8_t)((v & ~0x3u) | sel));
    return entries;
}

uint32_t CodecOf(uint32_t cmd) { return cmd >> 28; }

} // namespace

const char* CmdStatusName(CmdStatus s) {
    switch (s) {
        case CmdStatus::Ok:       return "ok";
        case CmdStatus::Timeout:  return "timeout";
        case CmdStatus::NotReady: return "transport not ready";
    }
    return "?";
}

const char* RingResultName(RingResult r) {
    switch (r) {
        case RingResult::Ok:               return "ok";
        case RingResult::NoRingSize:       return "no supported ring size";
        case RingResult::StopTimeout:      return "rings did not stop";
        case RingResult::CorbResetTimeout: return "CORB read pointer did not reset";
        case RingResult::StartTimeout:     return "rings did not start";
    }
    return "?";
}

// ---------------------------------------------------------------- CORB/RIRB

RingResult CorbRirb::Start(RegisterIo& io, const DmaBuffer& buf) {
    io_ = &io;
    running_ = false;
    resync_ = false;

    // 1. Both engines stopped before anything is reprogrammed
    io.Write8(CORBCTL, (uint8_t)(io.Read8(CORBCTL) & ~CORBCTL_RUN));
    io.Write8(RIRBCTL, (uint8_t)(io.Read8(RIRBCTL) & ~RIRBCTL_DMAEN));
    if (!WaitUntil(io, kRingTimeoutUs, [&] {
            return !(io.Read8(CORBCTL) & CORBCTL_RUN) && !(io.Read8(RIRBCTL) & RIRBCTL_DMAEN); }))
        return RingResult::StopTimeout;

    // 2. Sizes and addresses
    corb_entries_ = ChooseSize(io, CORBSIZE);
    rirb_entries_ = ChooseSize(io, RIRBSIZE);
    if (!corb_entries_ || !rirb_entries_) return RingResult::NoRingSize;
    corb_ = static_cast<volatile uint32_t*>(buf.cpu);
    rirb_ = reinterpret_cast<volatile uint32_t*>(static_cast<uint8_t*>(buf.cpu) + kCorbBytes);
    for (uint32_t i = 0; i < kCorbBytes / 4; ++i) corb_[i] = 0;
    for (uint32_t i = 0; i < kRirbBytes / 4; ++i) rirb_[i] = 0;
    io.Write32(CORBLBASE, buf.phys_lo);
    io.Write32(CORBUBASE, buf.phys_hi);
    io.Write32(RIRBLBASE, buf.phys_lo + kCorbBytes);
    io.Write32(RIRBUBASE, buf.phys_hi);

    // 3. CORB pointers: WP to 0; RP reset by setting and clearing CORBRPRST.
    // Some controllers (QEMU) clear the bit on their own, so seeing it set is
    // optional; seeing it clear again is not.
    io.Write16(CORBWP, 0);
    io.Write16(CORBRP, CORBRP_RST);
    WaitUntil(io, kRingTimeoutUs, [&] { return (io.Read16(CORBRP) & CORBRP_RST) != 0; });
    io.Write16(CORBRP, 0);
    if (!WaitUntil(io, kRingTimeoutUs, [&] { return (io.Read16(CORBRP) & CORBRP_RST) == 0; }))
        return RingResult::CorbResetTimeout;

    // 4. RIRB: WP reset (self-clearing), a status after every response.
    // Responses are polled: INTCTL stays 0, so the status raises no IRQ.
    io.Write16(RIRBWP, RIRBWP_RST);
    io.Write16(RINTCNT, 1);
    io.Write8(RIRBSTS, RIRBSTS_RINTFL | RIRBSTS_RIRBOIS);
    io.Write8(CORBSTS, CORBSTS_CMEI);

    // 5. Run
    io.Write8(RIRBCTL, RIRBCTL_DMAEN | RIRBCTL_RINTCTL);
    io.Write8(CORBCTL, CORBCTL_RUN);
    if (!WaitUntil(io, kRingTimeoutUs, [&] {
            return (io.Read8(CORBCTL) & CORBCTL_RUN) && (io.Read8(RIRBCTL) & RIRBCTL_DMAEN); })) {
        Stop();
        return RingResult::StartTimeout;
    }
    corb_wp_ = io.Read16(CORBWP) & 0xFF;
    rirb_rp_ = io.Read16(RIRBWP) & 0xFF;
    running_ = true;
    return RingResult::Ok;
}

void CorbRirb::Stop() {
    running_ = false;
    if (!io_) return;
    RegisterIo& io = *io_;
    io.Write8(CORBCTL, (uint8_t)(io.Read8(CORBCTL) & ~CORBCTL_RUN));
    io.Write8(RIRBCTL, (uint8_t)(io.Read8(RIRBCTL) & ~(RIRBCTL_DMAEN | RIRBCTL_RINTCTL)));
    WaitUntil(io, kRingTimeoutUs, [&] {
        return !(io.Read8(CORBCTL) & CORBCTL_RUN) && !(io.Read8(RIRBCTL) & RIRBCTL_DMAEN); });
}

bool CorbRirb::NextResponse(uint32_t* resp, uint32_t* resp_ex) {
    RegisterIo& io = *io_;
    if (io.Read8(RIRBSTS) & RIRBSTS_RIRBOIS) {      // counted once: cleared here
        ++stats_.overruns;
        io.Write8(RIRBSTS, RIRBSTS_RIRBOIS);
    }
    const uint32_t wp = io.Read16(RIRBWP) & 0xFF;
    if (wp == rirb_rp_) return false;
    rirb_rp_ = (rirb_rp_ + 1) % rirb_entries_;
    *resp = rirb_[rirb_rp_ * 2];
    *resp_ex = rirb_[rirb_rp_ * 2 + 1];
    // Clearing RINTFL lets a controller that pauses after RINTCNT responses
    // (QEMU does) go on.
    io.Write8(RIRBSTS, RIRBSTS_RINTFL);
    return true;
}

void CorbRirb::Drain() {
    uint32_t r, ex;
    // Bounded by the ring size: entries cannot appear faster than we read
    // them while no command is outstanding, apart from unsolicited ones.
    for (uint32_t n = 0; n < rirb_entries_ && NextResponse(&r, &ex); ++n) {
        if (ex & RESPEX_UNSOL) ++stats_.dropped_unsol;
        else ++stats_.dropped_stale;
    }
}

CmdStatus CorbRirb::Send(uint32_t cmd, uint32_t* response) {
    if (!running_) return CmdStatus::NotReady;
    RegisterIo& io = *io_;

    // Responses to earlier commands that timed out may still arrive: give
    // them a moment and drop them, so they cannot answer this command.
    if (resync_) {
        const uint32_t t0 = io.NowUs();
        while (io.NowUs() - t0 < kResyncUs) Drain();
        resync_ = false;
    }
    Drain();

    corb_wp_ = (corb_wp_ + 1) % corb_entries_;
    corb_[corb_wp_] = cmd;
    io.Write16(CORBWP, (uint16_t)corb_wp_);
    ++stats_.sent;

    const uint32_t codec = CodecOf(cmd);
    const uint32_t start = io.NowUs();
    for (;;) {
        uint32_t r, ex;
        while (NextResponse(&r, &ex)) {
            if (ex & RESPEX_UNSOL) { ++stats_.dropped_unsol; continue; }
            if ((ex & RESPEX_CODEC_MASK) != codec) { ++stats_.dropped_stale; continue; }
            *response = r;
            ++stats_.answered;
            return CmdStatus::Ok;
        }
        if (io.NowUs() - start > kCommandTimeoutUs) break;
    }
    ++stats_.timeouts;
    resync_ = true;
    return CmdStatus::Timeout;
}

// ---------------------------------------------------------------- immediate

CmdStatus Immediate::Send(uint32_t cmd, uint32_t* response) {
    if (!io_) return CmdStatus::NotReady;
    RegisterIo& io = *io_;
    // A previous command still busy (one that timed out) blocks the interface
    if (!WaitUntil(io, kCommandTimeoutUs, [&] { return (io.Read16(ICIS) & ICIS_ICB) == 0; })) {
        ++stats_.timeouts;
        return CmdStatus::Timeout;
    }
    io.Write16(ICIS, ICIS_IRV);                  // drop a stale response
    io.Write32(ICOI, cmd);
    io.Write16(ICIS, ICIS_ICB);                  // send
    ++stats_.sent;
    if (!WaitUntil(io, kCommandTimeoutUs, [&] {
            const uint16_t s = io.Read16(ICIS);
            return (s & ICIS_IRV) && !(s & ICIS_ICB); })) {
        ++stats_.timeouts;
        return CmdStatus::Timeout;
    }
    *response = io.Read32(ICII);
    io.Write16(ICIS, ICIS_IRV);
    ++stats_.answered;
    return CmdStatus::Ok;
}

}}}} // namespace
