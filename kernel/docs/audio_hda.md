# Intel HD Audio: detecting and resetting the controller

First stage of the HD Audio driver (issue #29). The kernel finds the
controller on PCI, maps its registers, reads what it can do and resets it to
a known state. The codecs, the output path and DMA come in later stages
(#30, #31 and #32); the programming interface is in [audio_api.md](audio_api.md).

## Files

| File | Role |
|---|---|
| `include/drivers/audio/hda/hda_regs.hpp` | Register offsets and bits (HDA specification 1.0a, section 3.3) |
| `include/drivers/audio/hda/hda_controller.hpp`, `src/drivers/audio/hda/hda_controller.cpp` | Reading capabilities, the reset and the safe state. No kernel dependencies: the host tests build the same file |
| `include/drivers/audio/hda/hda_driver.hpp`, `src/drivers/audio/hda/hda_driver.cpp` | Kernel driver: PCI search, BAR0 mapping, clock, logs |
| `tests/hda/test_hda_reset.cpp` | Host tests against a simulated controller |

`HdaDriver` is registered in `InitDrivers` next to the network drivers, and
`Activate()` runs with the others during hardware stage 2.

## Detection

- **Which devices:** any PCI function with class `0x04` (multimedia) and
  subclass `0x03` (HD Audio) is used, whatever its vendor. Every HDA
  controller has the same register interface, so a list of IDs is not needed.
  If there are several, the first one is used and the count is logged.
- **BAR0:** must be a memory BAR (32-bit, or 64-bit below 4 GiB). The 16 KiB
  register block is mapped uncached at kernel address `0x15040000`, just after
  the e1000's.
- **PCI command register:** memory decoding is turned on and bus mastering is
  turned off. Nothing does DMA yet; #30 turns bus mastering on when it sets up
  the CORB/RIRB rings.

If no device is found, the only effect is the line
`hda: no HD Audio controller` and boot continues exactly as before. If BAR0
is unusable, the driver logs why and does not touch the device.

## Capabilities

`ReadCapabilities` reads the following and changes nothing:

- `GCAP`: output, input and bidirectional streams, SDO lines and 64-bit support.
- `VMAJ`/`VMIN`: the version. It must be 1.x; a missing device reads all
  ones and is rejected before anything is written.
- `OUTPAY`/`INPAY`: the payload capability.

## Reset

`Reset` brings the controller to a known state in four steps.

1. **Quiesce.** Disable interrupts (`INTCTL` = 0). Clear the RUN bits of
   CORB, RIRB and every stream descriptor, and clear their status. Wait until
   they all read stopped.
2. **Enter reset.** Clear `WAKEEN` and `STATESTS`. Write `GCTL.CRST` = 0 and
   wait until it reads 0. Then hold it there for 100 µs.
3. **Leave reset.** Write `CRST` = 1 and wait until it reads 1.
4. **Codecs.** Wait 1 ms (the specification asks for at least 521 µs). Read
   `STATESTS`: bit *n* means a codec answered at address *n*. Clear it.
   Interrupts stay off.

**Every wait has a limit:**

| Wait | Limit |
|---|---|
| DMA engines stop | 10 ms |
| CRST reads 0 | 100 ms |
| CRST reads 1 | 100 ms |

When a limit expires, `Reset` gives up and calls `MakeSafe`, which never
waits. `MakeSafe` leaves the controller in this state:

- DMA stopped;
- interrupts and wake disabled;
- held in reset (`CRST` = 0).

The driver also turns bus mastering off and logs the reason. A controller
that does not answer therefore costs at most about 200 ms of boot time and
never hangs it.

**Time source.** Time comes from the TSC, calibrated against the PIT
(`net::stack::EnsureClock`/`NowUs`). This works with interrupts still off.
The waits use 32-bit microsecond differences, so they stay correct when the
counter wraps.

## What the log shows

QEMU with `-device intel-hda -device hda-duplex`:

```
hda: HD Audio controller found
hda.vendor: 0x8086
hda.device: 0x2668
hda.pci: 00:04.0
hda.irq: 11
hda.bar0: 0xFEBB0000
hda.version: 1.0, 4 out / 4 in / 0 bidir streams
hda.gcap: 0x4401
hda.reset: enter 59 us, leave 52 us, total 2189 us
hda.codecs (STATESTS): 0x0001
hda: controller reset, codecs not touched yet [ OK ]
```

`ich9-intel-hda` (8086:293E) gives the same result. Other programs can read
the result through `HdaDriver::Info()`. `HdaDriver::Registers()` returns the
mapped block only if the reset succeeded.

## Testing

Host tests (with AddressSanitizer and UBSan):

```
cmake --build <build> --target hda_tests
```

They drive `Reset` against `FakeHda`, a simulated controller with simulated
time. The fake follows the specification: a `CRST` change takes effect after
a delay, a reset clears the registers, and `STATESTS` and the stream status
are write-1-to-clear.

The tests cover these cases:

- reading the capabilities;
- the normal reset, including the 100 µs hold and the codec wait;
- a controller found with DMA running;
- several codecs, or none;
- a controller that never leaves reset, and one that never enters it;
- a slow controller that still finishes in time;
- a DMA engine that never stops;
- a missing device that reads all ones;
- the clock wrapping during a wait;
- two resets in a row;
- `MakeSafe`.

Removing any step of the reset (stopping DMA, the hold, the codec wait, the
version check, the safe state on failure, clearing `STATESTS`) makes at
least one test fail.

In QEMU, add the card with:

```
-audiodev none,id=snd0 -device intel-hda -device hda-duplex,audiodev=snd0
```

Boot without it to check that nothing changes.
