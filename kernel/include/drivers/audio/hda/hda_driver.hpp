#ifndef KOS_DRIVERS_AUDIO_HDA_DRIVER_HPP
#define KOS_DRIVERS_AUDIO_HDA_DRIVER_HPP

// Intel High Definition Audio: finding the controller on PCI and bringing it
// to a known state (#29). Codec commands (#30), the output path (#31) and
// DMA playback (#32) build on this.

#include <drivers/driver.hpp>
#include <drivers/audio/hda/hda_controller.hpp>
#include <drivers/audio/hda/hda_codec.hpp>
#include <drivers/audio/hda/hda_path.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

// What the driver found, for logs and the later stages.
struct ControllerInfo {
    bool     present;           // an HDA controller was found on PCI
    bool     ready;             // ... and it was reset successfully
    uint16_t vendor_id, device_id;
    uint16_t bus, device, function;
    uint8_t  irq_line;
    uint32_t bar0_phys;
    Capabilities caps;
    ResetReport  reset;
    uint32_t controllers_found; // HDA functions seen on PCI (the first is used)
};

class HdaDriver : public kos::drivers::Driver {
public:
    // Scans PCI, maps the registers and resets the controller. Without a
    // controller it only logs that there is none.
    void Activate() override;

    // The controller found by Activate (present == false when none).
    static const ControllerInfo& Info();
    // Mapped BAR0, or nullptr when the controller is not ready.
    static volatile uint8_t* Registers();

    // Codecs read at boot (at most kMaxCodecs).
    static uint32_t CodecCount();
    static const Codec* GetCodec(uint32_t index);
    // How commands reach the codecs, or nullptr when they do not answer.
    // Not thread-safe: today only the boot thread sends commands.
    static CommandTransport* Commands();
    // The analog output route, set up and muted at boot; nullptr when none.
    static const OutputPath* Output();
    // Unmute when a stream starts, mute when it stops (#32). Not thread-safe.
    static CmdStatus SetOutputMuted(bool muted);
    // Controller, transport, codec topology and output route as text (the "hdainfo" command)
    static void Describe(LineSink sink, void* ctx);
};

}}}} // namespace

#endif
