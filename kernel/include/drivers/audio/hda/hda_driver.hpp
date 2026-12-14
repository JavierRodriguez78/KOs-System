#ifndef KOS_DRIVERS_AUDIO_HDA_DRIVER_HPP
#define KOS_DRIVERS_AUDIO_HDA_DRIVER_HPP

// Intel High Definition Audio: finding the controller on PCI and bringing it
// to a known state (#29). Codec commands (#30), the output path (#31) and
// DMA playback (#32) build on this.

#include <drivers/driver.hpp>
#include <drivers/audio/hda/hda_controller.hpp>
#include <drivers/audio/hda/hda_codec.hpp>
#include <drivers/audio/hda/hda_path.hpp>
#include <drivers/audio/hda/hda_stream.hpp>

namespace kos { namespace arch { namespace x86 { namespace hardware { namespace interrupts {
class InterruptManager;
}}}}}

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
    // The interrupt manager is used only when a controller with an output
    // route is found: then the stream's IRQ line is claimed.
    explicit HdaDriver(kos::arch::x86::hardware::interrupts::InterruptManager* interrupts);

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

    // PCM output inside the kernel (#32): S16LE stereo at Output()->rate.
    // One user at a time: claim the output first (the audio service for
    // programs, or hdatone), release it after OutputClose.
    static bool OutputClaim();
    static void OutputRelease();
    // Open the stream (muted, not running).
    static bool OutputOpen();
    // Non-blocking pieces, for the audio service (#34):
    static uint32_t OutputFree();                                   // frames a write takes now
    static uint32_t OutputWriteNow(const int16_t* samples, uint32_t frames);
    static bool OutputStart();                                      // run the DMA, unmute
    static void OutputEndOfData();
    static bool OutputDrained();
    static uint32_t OutputUnplayed();                               // written data not heard yet
    static uint32_t OutputRewind(uint32_t keep_frames, uint32_t max_frames); // take back unfetched data (#35)
    static uint32_t OutputRingFrames();                             // frames the ring holds
    static bool OutputFailed();
    // Blocking write: starts the stream once the ring is full, then waits for
    // room. Returns the frames taken; fewer when the stream fails or makes no
    // progress for 500 ms.
    static uint32_t OutputWrite(const int16_t* samples, uint32_t frames);
    // Play what was written (starting if needed) and wait until it has played.
    static bool OutputDrain();
    // Mute, stop the DMA engine (confirmed) and free the ring.
    static StopResult OutputClose();
    static StreamStats OutputStats();
    // The "hdatone" test: a sine for `ms`; with stall_ms, the writer stops
    // half-way for that long (underrun). Reports through sink.
    static bool PlayTone(uint32_t freq, uint32_t ms, uint32_t stall_ms, LineSink sink, void* ctx);
    // Opt-in boot self-test (#33): when QEMU passes
    //   -fw_cfg name=opt/kos/audiotest,string=<hz>:<ms>[:<stall_ms>]
    // a thread plays that tone once and logs "audiotest: ..." lines, ending
    // with "audiotest: done ok" or "audiotest: done FAILED". Without the
    // file it does nothing. Call once multitasking runs.
    static void StartSelfTest();

    static kos::arch::x86::hardware::interrupts::InterruptManager* Interrupts();
    static RegisterIo* Io();

private:
    static void SetupInterrupt();
};

}}}} // namespace

#endif
