// Intel HDA controller: capabilities and reset (see hda_controller.hpp).
// Plain C++ with no kernel dependencies: also built by the host tests.

#include <drivers/audio/hda/hda_controller.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

namespace {

// Wait until cond(io) holds, at most timeout_us. Returns the time waited, or
// timeout_us + 1 when it never held.
template <typename Cond>
uint32_t WaitFor(RegisterIo& io, uint32_t timeout_us, Cond cond) {
    const uint32_t start = io.NowUs();
    for (;;) {
        if (cond(io)) return io.NowUs() - start;
        const uint32_t waited = io.NowUs() - start;
        if (waited > timeout_us) return timeout_us + 1;
    }
}

void Pause(RegisterIo& io, uint32_t us) {
    const uint32_t start = io.NowUs();
    while (io.NowUs() - start < us) {}
}

uint32_t StreamCount(const Capabilities& caps) {
    const uint32_t n = caps.StreamCount();
    return n > kMaxStreams ? kMaxStreams : n;
}

bool DmaStopped(RegisterIo& io, uint32_t streams) {
    if (io.Read8(CORBCTL) & CORBCTL_RUN) return false;
    if (io.Read8(RIRBCTL) & RIRBCTL_DMAEN) return false;
    for (uint32_t i = 0; i < streams; ++i)
        if (io.Read8(SdOffset(i) + SD_CTL) & SDCTL_RUN) return false;
    return true;
}

// Clear the run bits (and the stream reset bit) without waiting.
void StopDma(RegisterIo& io, uint32_t streams) {
    io.Write8(CORBCTL, (uint8_t)(io.Read8(CORBCTL) & ~CORBCTL_RUN));
    io.Write8(RIRBCTL, (uint8_t)(io.Read8(RIRBCTL) & ~RIRBCTL_DMAEN));
    for (uint32_t i = 0; i < streams; ++i) {
        const uint32_t sd = SdOffset(i);
        io.Write8(sd + SD_CTL, (uint8_t)(io.Read8(sd + SD_CTL) & ~(SDCTL_RUN | SDCTL_SRST)));
        io.Write8(sd + SD_STS, SDSTS_ALL);          // write 1 to clear
    }
}

} // namespace

const char* ResultName(ResetResult r) {
    switch (r) {
        case ResetResult::Ok:                return "ok";
        case ResetResult::BadVersion:        return "not an HDA 1.x controller";
        case ResetResult::StopDmaTimeout:    return "DMA engines did not stop";
        case ResetResult::EnterResetTimeout: return "controller did not enter reset";
        case ResetResult::LeaveResetTimeout: return "controller did not leave reset";
    }
    return "?";
}

Capabilities ReadCapabilities(RegisterIo& io) {
    Capabilities c;
    c.gcap = io.Read16(GCAP);
    c.version_minor = io.Read8(VMIN);
    c.version_major = io.Read8(VMAJ);
    c.output_streams = GcapOss(c.gcap);
    c.input_streams = GcapIss(c.gcap);
    c.bidir_streams = GcapBss(c.gcap);
    const uint32_t nsdo = GcapNsdo(c.gcap);
    c.sdo_lines = nsdo == 0 ? 1u : nsdo == 1 ? 2u : 4u;
    c.addr64 = (c.gcap & GCAP_64OK) != 0;
    c.output_payload = io.Read16(OUTPAY);
    c.input_payload = io.Read16(INPAY);
    return c;
}

void MakeSafe(RegisterIo& io, const Capabilities& caps) {
    StopDma(io, StreamCount(caps));
    io.Write32(INTCTL, 0);
    io.Write16(WAKEEN, 0);
    io.Write32(GCTL, io.Read32(GCTL) & ~GCTL_CRST);
}

ResetReport Reset(RegisterIo& io, const Capabilities& caps) {
    ResetReport rep;
    rep.result = ResetResult::Ok;
    rep.codec_mask = 0;
    rep.enter_us = rep.leave_us = 0;
    const uint32_t start = io.NowUs();
    auto fail = [&](ResetResult r) {
        MakeSafe(io, caps);
        rep.result = r;
        rep.total_us = io.NowUs() - start;
        return rep;
    };

    // A missing or foreign device reads all ones (or zeros)
    if (caps.version_major != 1) return fail(ResetResult::BadVersion);

    // 1. Nothing may be doing DMA or raising interrupts across the reset
    const uint32_t streams = StreamCount(caps);
    io.Write32(INTCTL, 0);
    StopDma(io, streams);
    if (WaitFor(io, kStopDmaTimeoutUs, [streams](RegisterIo& r) { return DmaStopped(r, streams); }) >
        kStopDmaTimeoutUs)
        return fail(ResetResult::StopDmaTimeout);

    // 2. Enter reset and wait until the controller says so
    io.Write16(WAKEEN, 0);
    io.Write16(STATESTS, 0x7FFF);                      // write 1 to clear
    io.Write32(GCTL, io.Read32(GCTL) & ~GCTL_CRST);
    rep.enter_us = WaitFor(io, kEnterResetTimeoutUs, [](RegisterIo& r) { return (r.Read32(GCTL) & GCTL_CRST) == 0; });
    if (rep.enter_us > kEnterResetTimeoutUs) return fail(ResetResult::EnterResetTimeout);
    Pause(io, kResetHoldUs);

    // 3. Leave reset
    io.Write32(GCTL, io.Read32(GCTL) | GCTL_CRST);
    rep.leave_us = WaitFor(io, kLeaveResetTimeoutUs, [](RegisterIo& r) { return (r.Read32(GCTL) & GCTL_CRST) != 0; });
    if (rep.leave_us > kLeaveResetTimeoutUs) return fail(ResetResult::LeaveResetTimeout);

    // 4. Codecs on the link report in through STATESTS
    Pause(io, kCodecWakeUs);
    rep.codec_mask = (uint16_t)(io.Read16(STATESTS) & 0x7FFF);
    io.Write16(STATESTS, rep.codec_mask);              // clear what was reported
    io.Write32(INTCTL, 0);                             // still no interrupts (#32)
    rep.total_us = io.NowUs() - start;
    return rep;
}

}}}} // namespace
