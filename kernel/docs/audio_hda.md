# Intel HD Audio: controller and codecs

The first stages of the HD Audio driver:

- **#29.** The kernel finds the controller on PCI, maps its registers, reads
  what it can do and resets it to a known state.
- **#30.** It then talks to the codecs and reads their topology.
- **#31.** It picks an analog output and sets up a route from a DAC to it,
  muted.

Stream DMA comes next (#32). The programming interface is in
[audio_api.md](audio_api.md).

## Files

| File | Role |
|---|---|
| `include/drivers/audio/hda/hda_regs.hpp` | Register offsets and bits (HDA specification 1.0a, section 3.3) |
| `include/drivers/audio/hda/hda_controller.hpp`, `src/drivers/audio/hda/hda_controller.cpp` | Reading capabilities, the reset and the safe state. No kernel dependencies: the host tests build the same file |
| `include/drivers/audio/hda/hda_driver.hpp`, `src/drivers/audio/hda/hda_driver.cpp` | Kernel driver: PCI search, BAR0 mapping, clock, logs |
| `include/drivers/audio/hda/hda_command.hpp`, `src/drivers/audio/hda/hda_command.cpp` | Command transports: CORB/RIRB and the immediate interface. No kernel dependencies |
| `include/drivers/audio/hda/hda_codec.hpp`, `src/drivers/audio/hda/hda_codec.cpp` | Codec enumeration and its text description. No kernel dependencies |
| `tests/hda/test_hda_reset.cpp` | Host tests of the reset against a simulated controller |
| `include/drivers/audio/hda/hda_path.hpp`, `src/drivers/audio/hda/hda_path.cpp` | Output route: choice, search, programming, mute/unmute. No kernel dependencies |
| `include/drivers/audio/hda/hda_text.hpp` | The fixed-size text line the diagnostics are built with |
| `tests/hda/fake_hda.hpp` | Simulated controller and codecs shared by the host tests |
| `tests/hda/test_hda_path.cpp` | Host tests of the output route |
| `tests/hda/test_hda_codec.cpp` | Host tests of the transports and enumeration against a simulated controller and codecs |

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
  turned off here. It is turned on only when the CORB/RIRB rings are set up
  (see below), and off again if they cannot be used.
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
hda: controller reset [ OK ]
hda.commands: CORB/RIRB, 256/256 entries
codec 0: vendor 0x1af4 device 0x0022 rev 0x00100101, 1 function group(s), 4 widgets, 31 commands
  group 0x01 audio, nodes 0x02+4 rates 16000,22050,32000,44100,48000,88200,96000 bits 16
    0x02 audio-out stereo rates 16000,22050,32000,44100,48000,88200,96000 bits 16 out-amp 75 steps mute
    0x03 pin stereo line-out/jack [out] cfg 0x00004010 ctl 0x40 <- 0x02
    0x04 audio-in stereo rates 16000,22050,32000,44100,48000,88200,96000 bits 16 in-amp 75 steps mute <- 0x05
    0x05 pin stereo line-in/jack [in] cfg 0x00805020 ctl 0x20
hda.commands: 32 sent, 32 answered, 0 timeouts, 0 stale, 0 unsolicited
```

`ich9-intel-hda` (8086:293E) gives the same result. Other programs can read
the result through `HdaDriver::Info()`. `HdaDriver::Registers()` returns the
mapped block only if the reset succeeded.

## Codec commands (#30)

A command is a 32-bit word: the codec address (bits 31:28), the node (27:20)
and a 12-bit verb with an 8-bit payload. The answer is one 32-bit word. Two
transports implement `CommandTransport::Send(cmd, &response)`.

**CORB/RIRB (normal path).**

- **Memory.** One 4 KiB heap page holds both rings: the CORB (256 × 4 bytes)
  at offset 0 and the RIRB (256 × 8 bytes) at offset 1024. Within one page the
  memory is physically contiguous and 128-byte aligned. The address comes from
  `Paging::GetPhys`. PCI DMA on x86 is cache-coherent, so `volatile` accesses
  are enough.
- **Setup.**
  1. Stop both engines.
  2. Pick the largest supported size.
  3. Program the bases.
  4. Reset `CORBRP`. Some controllers clear the reset bit on their own, as
     QEMU does: the driver accepts that, but still waits for the bit to read 0.
  5. Reset `RIRBWP` and set `RINTCNT` = 1.
  6. Start both engines.

  Every step has a 1 ms limit.
- **`RIRBCTL.RINTCTL` is on, but `INTCTL` stays 0.** Responses are polled, so
  no IRQ is raised. QEMU (like some hardware) stops after `RINTCNT` responses
  until software clears `RIRBSTS.RINTFL`, and it only sets that bit when
  `RINTCTL` is on. Without it the second command never got an answer.
- **Polling.** `Send` writes the command, advances `CORBWP` and polls
  `RIRBWP`. After each response it clears `RINTFL`.

**Correlation.** One command is outstanding at a time. A response is accepted
only if it is solicited (bit 4 of the extended word clear) and comes from the
codec the command went to (bits 3:0). Anything else is dropped and counted:
unsolicited responses, responses from other codecs, and late responses.

**Late responses.** After a timeout, the next `Send` first waits 1 ms and
drops whatever arrives, so a late response to the old command cannot answer
the new one. If a response comes later than the timeout plus that 1 ms, from
the same codec, it would be taken as the answer to the next command; no
specification-conforming codec is that slow. RIRB overruns are counted.

**Immediate interface (fallback).** `ICOI`/`ICII`/`ICIS`, one command at a
time and no DMA. It is used when the rings cannot start or when the first
codec does not answer through them. The rings are then stopped and bus
mastering is turned off. The specification makes this interface optional;
QEMU has it, and it gives the same topology.

**Limits.** Each command times out after 10 ms. A codec is abandoned after
3 unanswered commands, which costs at most about 35 ms per codec. A dead link
therefore never stops the boot.

## Codec topology (#30)

For each codec bit in `STATESTS` (at most 4 codecs are kept), the driver reads
the following, using only GET verbs, so a walk changes nothing in the codec:

- **Root node:** the vendor and device ID, the revision and the function
  groups. A vendor ID of 0 or all ones means there is no codec.
- **Each function group:** its type. Audio groups also get their
  capabilities, PCM rates and sample sizes, formats, default amplifiers and
  power states. Modem and vendor groups are listed but not walked.
- **Each widget of an audio group:**
  - type (converter, mixer, selector, pin, power, ...) and capabilities;
  - amplifier and format capabilities: the group's, unless the widget
    overrides them;
  - pins: pin capabilities, configuration default and pin control;
  - the connection list, short or long form, with ranges expanded;
  - the selected input (not for mixers);
  - the power state, when the widget has power control.

**Bounds** on values the codec reports:

| Value | Limit |
|---|---|
| Function groups | 2 per codec |
| Widgets | 64 per codec |
| Node numbers | stay below 0x100 (a command cannot address higher ones) |
| Connections kept | 16 per widget; longer lists are flagged as truncated |
| Connection list length | 64; a longer one is flagged as invalid |

Ranges that go backwards or are too large are skipped and flagged. A failed
command marks the widget `INCOMPLETE`.

**Results.** The topology stays in `HdaDriver::GetCodec(i)` for the output
path (#31). It is logged at boot, and the shell command `hdainfo` prints it
again together with the controller and the transport statistics. The same
codec always produces the same text.

QEMU's `hda-micro` codec gives the same layout as `hda-duplex`, with
`speaker` and `mic-in` pins. `-device intel-hda` with no codec logs
`hda: no codec on the link`.

## Output route (#31)

The route is found from the topology read in #30. No node number of any
particular codec appears in the code.

**Pin choice.** Only pins that meet all of these are candidates:

- they can drive an output;
- they are not digital;
- their configuration default does not say "no physical connection";
- they have at least one input.

Candidates are tried in this order:

1. by default device: line-out, then speaker, then headphones, then other
   outputs, then jacks whose default use is an input;
2. then by association;
3. then by sequence;
4. then by node number.

**Route.** A breadth-first search goes from the pin through mixers and
selectors to a DAC. It finds the shortest route, at most 5 widgets including
the pin and the DAC; ties go to the earlier connection. A DAC is usable if it
is analog and stereo, and supports PCM with 16-bit samples at 48 kHz, or at
44.1 kHz when 48 kHz is missing. The format word (`0x0011` for 48 kHz 16-bit
stereo) is the same one `SDnFMT` will take in #32.

**When nothing is usable,** the log says why, pin by pin. For a pin, it says
whether it is input only, digital, not connected, or has no route. Each DAC
the search reached but could not use gets a line of its own:

```
hda.output: codec 0, pins by preference:
  pin 0x05 line-out/jack: no route to a usable DAC within 5 widgets
    dac 0x02 reachable but unusable: digital
    dac 0x03 reachable but unusable: mono
  pin 0x06 spdif-out/jack: digital
hda: no codec has a usable analog output: audio unavailable
```

The first codec, in address order, that has a route is used.

**Programming.** `ConfigurePath` does the following:

1. Powers the function group to D0. It polls for the actual state at most 64
   times, then gives a warning instead of waiting longer.
2. Powers the route's widgets that have their own power control.
3. Sets the DAC's format, and stream tag 0, so the DAC is not attached to any
   stream until #32.
4. Selects the route's input on selectors, and on pins with several inputs.
5. Mutes every input of the route's mixers. Inputs that are not on the route
   stay muted for good.
6. Sets the route's amplifiers to 0 dB (their offset step), but muted.
7. Disables the pin's output.
8. Turns on the external amplifier (EAPD) when the pin has one. The route is
   still muted.

**Read-back.** It then reads back the format, the selections, the amplifiers
and the pin control. A value the codec did not keep is reported as a warning,
not an error.

**QEMU and pin control.** QEMU refuses to change pin control (it always reads
`0x40`), so in QEMU the silence comes from the DAC's muted amplifier, which
QEMU does honour:

```
  pin 0x03 line-out/jack: chosen
    warning: pin control of 0x03 reads 0x0040, expected 0x0000
output: codec 0 pin 0x03 line-out <- 0x02 audio-out, 48000 Hz 16-bit stereo (format 0x0011), muted (pin always enabled: silenced by the amps)
```

If the pin stays enabled and no amplifier on the route can mute, the route
could not be kept silent. `ConfigurePath` then fails with `CannotSilence`, and
the driver does not use that route.

**Mute and unmute.** `SetPathMuted` (`HdaDriver::SetOutputMuted`) is for
starting and stopping a stream (#32). Neither direction makes an intermediate
step audible:

- **Unmuting:** enable the pin output first (plus headphone drive on headphone
  pins), then unmute the amplifiers at 0 dB.
- **Muting:** mute the amplifiers first, then disable the pin.

`hdainfo` shows the route and whether it is muted.

**Limitations.** These are not promises of universal compatibility:

- Codecs that need vendor verbs, coefficients or GPIO, for example to power
  an external amplifier, will set up a route but stay silent.
- Only one output is driven. A laptop with a speaker and a headphone jack gets
  the speaker, because jack detection is not done.
- The search goes through 3 mixers or selectors at most.
- Only stereo DACs with 16-bit samples at 44.1 or 48 kHz are used.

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

`test_hda_codec.cpp` uses `FakeController`. It runs the CORB/RIRB by "DMA"
into host memory, implements the immediate interface, and behaves as QEMU
does: `CORBRP` reset clears itself, and the controller pauses after
`RINTCNT` responses. It answers with configurable codecs. The tests cover:

- **Rings:**
  - starting them, with a self-clearing or a read-back `CORBRP` reset;
  - 16-entry rings;
  - no supported size, a stuck reset and a stuck start, each within its time
    limit;
  - 600 commands, so both rings wrap;
  - the QEMU stall when `RINTCTL` is off (a regression test).
- **Responses:**
  - a silent codec times out;
  - a late response is not taken for the next command;
  - unsolicited responses and responses from another codec are dropped;
  - an overrun is counted;
  - a slow codec still answers in time.
- **Topology:**
  - the `hda-duplex` text exactly as QEMU printed it, through both transports;
  - a richer codec: mixer, selector, ranges, a long-form list, overrides, a
    power widget, a digital pin, a modem group and a truncated list, with its
    expected text;
  - a codec that stops answering mid-walk is abandoned within its time limit;
  - an absent codec, and one that answers all zeros;
  - nonsense counts (255 groups, 255 widgets, backward ranges, over-long
    lists) stay within the limits.

`test_hda_path.cpp` uses codecs that keep what SET verbs change, so the
tests read back the codec's own state. The QEMU codec model also refuses pin
control, as QEMU does. The tests cover:

- **QEMU's codec:**
  - the route `0x03 <- 0x02` and its format;
  - muted at 0 dB after setup;
  - unmuting and muting again.
- **Safety:**
  - enumeration and the route choice send no SET verb;
  - setup never writes an unmuted amplifier or an enabled pin;
  - unmuting enables the pin before the amplifiers, and muting reverses that.
- **Choice and search:**
  - a route through a mixer: pin selection, EAPD, headphone drive, and the
    mixer's other inputs kept muted;
  - pin preference, with fallback to the speaker;
  - the exact diagnostic text when no output is usable (digital, mono and
    8-bit-only DACs; digital, unconnected and input-only pins);
  - a DAC with only 44.1 kHz;
  - the depth limit, and the shortest route winning with the selector switched;
  - cycles.
- **Codec behaviour:**
  - values the codec does not keep produce warnings;
  - the power-state wait is bounded;
  - a codec that stops answering during setup;
  - a route without a mute;
  - a route that cannot be silenced.

Each of 18 deliberate breakages of `hda_path.cpp` makes a test fail. A
missing depth limit is caught by UBSan, because the route overflows its
array. The other 17 are:

- no pin ranking;
- digital or 8-bit DACs, or unconnected pins, accepted;
- no cycle guard;
- 44.1 kHz preferred over 48 kHz;
- no input selection;
- mixer inputs not muted;
- setup unmuting;
- the pin left on;
- unmute order swapped;
- no headphone drive;
- wrong gain;
- unbounded power poll;
- no `CannotSilence`;
- not stopping after a failed command;
- no EAPD.

Mutation check of the transports and enumeration: each of these changes makes
a test fail (the widget limit one is caught by AddressSanitizer):

- `RINTCTL` off;
- no resync after a timeout;
- no codec address check;
- no unsolicited check;
- no command timeout;
- no abandoning a silent codec;
- no widget limit;
- no range expansion;
- no cap on the list length;
- amplifier capabilities not inherited from the group.

In QEMU, add the card with:

```
-audiodev none,id=snd0 -device intel-hda -device hda-duplex,audiodev=snd0
```

Boot without it to check that nothing changes.
