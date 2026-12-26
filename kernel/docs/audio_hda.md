# Intel HD Audio: controller and codecs

The Intel HD Audio driver, stage by stage:

- **#29.** The kernel finds the controller on PCI, maps its registers, reads
  what it can do and resets it to a known state.
- **#30.** It then talks to the codecs and reads their topology.
- **#31.** It picks an analog output and sets up a route from a DAC to it,
  muted.
- **#32.** It plays PCM through a DMA ring of buffer descriptors.
- **#33.** QEMU gets an Intel HDA card, and a self-test checks the sound it
  plays.

Programs do not use the driver directly. They use the audio service and its
API, [`<kos/audio.h>`](audio_api.md): streams, mixing, volume and rate
conversion (#34–#36). [`playwav`](playwav.md) plays WAV files (#37).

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
| `include/drivers/audio/hda/hda_stream.hpp`, `src/drivers/audio/hda/hda_stream.cpp` | Output stream: BDL, ring, position, underruns, interrupt, stop. No kernel dependencies |
| `src/drivers/audio/hda/hda_pcm.cpp` | Kernel side of playback: DMA pages, spin lock, IRQ handler, blocking output, `hdatone` |
| `tests/hda/test_hda_stream.cpp` | Host tests of the stream against a simulated DMA engine |
| `include/drivers/qemu/fw_cfg.hpp`, `src/drivers/qemu/fw_cfg.cpp` | QEMU fw_cfg reader: named files the host passes to the guest |
| `../tools/audio_test.py` | Boots KOs headless with audio to a WAV and checks the tone |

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

## Where it shows

- **System Hardware** (desktop): the Overview tab has an "Audio" line, and
  the Audio tab shows the controller (PCI location, IDs, HDA version, stream
  counts, IRQ), each codec (vendor, ID, address, widgets), the analog output
  route and rate, whether `audiod` runs, the streams open and the master
  volume. The PCI tab names class 04 ("HD Audio") and the Intel HDA IDs.
  Without a card it says "No sound card"; a multimedia device KOs has no
  driver for is shown as such.
- **`lshw`** (terminal): an "Audio devices" section lists PCI multimedia
  devices, then the outputs programs see through `<kos/audio.h>` and their
  master volume.
- **`hdainfo`** (terminal, Ring 3): the PCM output name, formats, rates and channels; raw controller/codec/route diagnostics remain in the kernel.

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
path (#31). It is logged at boot, and the internal driver diagnostic prints it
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

The internal driver diagnostic shows the route and whether it is muted.

**Limitations.** These are not promises of universal compatibility:

- Codecs that need vendor verbs, coefficients or GPIO, for example to power
  an external amplifier, will set up a route but stay silent.
- Only one output is driven. A laptop with a speaker and a headphone jack gets
  the speaker, because jack detection is not done.
- The search goes through 3 mixers or selectors at most.
- Only stereo DACs with 16-bit samples at 44.1 or 48 kHz are used.

## PCM playback (#32)

`OutputStream` drives one output stream descriptor: the first output one
(index `ISS`, 4 in QEMU) with stream tag 1. The DAC is told the tag with
`SET_CONVERTER_STREAM (1 << 4)` when the stream opens, and 0 when it closes.

**Memory.** A ring of 8 periods of 1024 frames (S16LE stereo, 4 KiB each,
170 ms at 48 kHz) plus one page for the BDL. 4 periods were tried first and
were not enough: in QEMU a 2 ms sleep of the writer sometimes takes 60–80 ms
to return, more than the 3 writable periods (64 ms) of a 4-period ring. Every page is a 4 KiB-aligned
heap page, so the 128-byte alignment of the BDL and buffers holds. Pages are
zeroed before the controller sees them. Every BDL entry has IOC set, so
there is one interrupt per period.

**Position.** `played_` and `written_` count bytes since the start in 64 bits.
LPIB is read under the lock (in the IRQ, and in every call of the writer)
and its change, modulo the ring, is added to `played_`. A missed interrupt
costs nothing as long as someone reads LPIB within one ring. The writer may
fill up to one ring ahead of the period being played; every period the
controller has finished is zeroed.

**Underrun.** The controller fetches up to `SD_FIFOS` bytes past LPIB, so
`played_ + FIFOS` is what it has already taken. When the writer is behind
that point:

- the periods it has not filled were zeroed, so silence plays, never stale
  data;
- the stream counts one underrun per gap and records where the first one
  happened;
- writing resumes at the first period boundary past the FIFO. Late samples
  are not played late forever, and none disappear into the FIFO.

After `EndOfData` (draining), running out is the end, not an underrun.

**Rewind (#35).** `Rewind(keep_frames, max_frames)` takes back the newest
written data the controller has not fetched, so the mixer can write it
again (a stream stopped, started or changed volume). It never goes before
`played_ + FIFOS` plus `keep_frames` (the audio service keeps one period:
what may already be on its way while it mixes again), nor before the last
underrun gap. The slots taken back are zeroed, so if nothing replaces them
silence plays, never the old mix; `written_` moves back and the next
`Write` goes there.

**Interrupt.** One handler on the controller's PCI IRQ line, registered only
when an output route exists. Under the spin lock it:

- acknowledges the stream status;
- counts FIFO errors;
- updates the position and clears finished periods.

There is no allocation, mixing or logging in it. A descriptor error stops
the stream and puts it in `Error`; the writer then gets nothing more
accepted.

**Stop.** In order:

1. Mute: the amplifiers, then the pin.
2. Clear `RUN` and the stream's interrupt enables, then wait up to 10 ms for
   `RUN` to read 0.
3. If it does not, try a stream reset (`StoppedByReset`).
4. If the engine is still running, the ring is never freed (`NotStopped`,
   quarantined): memory the controller may still read is never returned to
   the heap.

**API.** `HdaDriver::OutputOpen`, `OutputWrite` (blocking, starts the
stream when the ring is full), `OutputDrain`, `OutputClose` and
`OutputStats`. When the stream makes no progress for 500 ms, the blocking
calls give up instead of hanging. One stream at a time; programs get their
own streams in #34, and the audio service mixes them into this one (#35)
with the non-blocking calls (`OutputWriteNow`, `OutputFree`,
`OutputUnplayed`, `OutputRewind`, `OutputRingFrames`).

**Internal driver self-test** (`opt/kos/audiotest=hz:ms:stall_ms`) plays a sine from a 256-entry table with a
32-bit phase accumulator. With `stall_ms` the writer sleeps half-way, which
forces an underrun. In QEMU (`hda-duplex`, captured with
`-audiodev wav,...`):

```
hdatone: 440 Hz, 3000 ms at 48000 Hz: 144000 frames written, 144155 played, 2938 ms
  ring 8 x 1024 frames, 17 wraps, 140 irqs, 0 underruns, 0 fifo errors, 0 descriptor errors
  drained, stopped, ring freed, longest writer wait 62 ms
hdatone: 440 Hz, 2000 ms at 48000 Hz: 96000 frames written, 108529 played, 2216 ms, 12288 silent frames from frame 48170
  ring 8 x 1024 frames, 13 wraps, 105 irqs, 1 underruns, 0 fifo errors, 0 descriptor errors
  drained, stopped, ring freed, longest writer wait 63 ms
```

The second run is the internal fixture `440:2000:400`. "longest writer wait" is the
longest a 2 ms sleep of the writer actually took: the scheduling latency the
ring has to cover.

The WAV of three 3-second tones (440, 1000 and 440 Hz) plus the forced stall
measures exactly those frequencies. Its only discontinuities are at the
changes between tones and at the edges of the stall. The 400 ms stall leaves
256 ms of silence: the stall minus the buffered ring.

## Audio in QEMU (#33)

Audio is opt-in everywhere. Normal runs have no sound card and boot as
before.

**CMake targets.** The `KOS_AUDIO` cache variable adds an Intel HDA
controller with an `hda-duplex` codec to every `qemu*` target:

| `-DKOS_AUDIO=` | Effect |
|---|---|
| `off` (default) | no audio device |
| `wav` | output written to `<build>/kos-audio.wav`: headless, no host sound needed |
| `none` | output discarded (exercises the driver only) |
| `pa`, `pipewire`, `alsa`, `sdl`, `coreaudio`, `dsound` | played through that host backend, to listen locally |

```
cmake -S . -B <build> -DKOS_AUDIO=pa     # then: cmake --build <build> --target qemu
```

To listen in protected mode, run `audiodemo play 440 2000` in a terminal.
Run `hdatone 440 2000 --volume 10` in either shell to test the PCM service in Ring 3.
The raw driver self-test remains an explicit emulator boot fixture, not a shell command. On WSL use `pa`: WSLg provides a PulseAudio server.

**Docker.** Containers always have the Intel HDA card, so programs find a
device. noVNC carries only the screen, so the sound reaches the host
another way, chosen with `AUDIO`:

- `auto` (default): `pa` when the host has a PulseAudio socket, `none`
  otherwise.
- `pa`: the container plays through the host's PulseAudio, at 48 kHz.
  `make docker-run` mounts the socket at `/run/kos-pulse/native`, along with
  the pulse cookie when there is one. The socket is WSLg's
  `/mnt/wslg/PulseServer` on Windows/WSL2, which plays through Windows'
  speakers, or `$XDG_RUNTIME_DIR/pulse/native` on Linux (PulseAudio or
  PipeWire). `PULSE_SOCKET=/path` picks another one.
- `none`: the sound is discarded.
- `wav`: the sound is written to `output/kos-audio.wav`. The WAV header is
  completed when QEMU exits, on `make docker-stop`.
- `off`: no card.

Add `AUDIO_TEST=440:1000` to have KOs play a tone at boot.

The image takes QEMU's PulseAudio driver (`audio-pa.so`, 27 KB) from
`qemu-system-gui` without installing that package, which would bring GTK
and SDL. Only `libpulse0` is added with it.

Unlike Docker, the CMake `qemu*` targets stay opt-in (`KOS_AUDIO=off`).

**Self-test.** When QEMU passes
`-fw_cfg name=opt/kos/audiotest,string=<hz>:<ms>[:<stall_ms>]`, KOs:

1. waits one second after multitasking starts;
2. plays that tone once in a thread of its own, the same way `hdatone` does
   (same sine table, phase starting at 0, so the output is deterministic);
3. logs `audiotest: ...` lines on the serial port, ending with
   `audiotest: done ok` or `audiotest: done FAILED`.

QEMU splits option values at commas, hence the colons. Without that
fw_cfg file nothing happens. fw_cfg is read at ports `0x510`/`0x511`; on
hardware that is not QEMU the signature does not match and nothing is read.

**Automatic check.** Two ways to run it:

```
cmake --build <build> --target audio-test
python3 tools/audio_test.py run [--hz 440] [--ms 1000] [--stall 0] [--iso ...] [--out DIR]
python3 tools/audio_test.py check FILE.wav [--hz ...] [--ms ...]
```

`run` boots the ISO with `-display none`, Intel HDA, the `wav` backend and
the fw_cfg file. It waits for `audiotest: done` (300 s at most), stops QEMU
with SIGTERM so the WAV is closed, and checks the WAV:

- it is not silent (peak ≥ 1000);
- the frequency, from rising zero crossings, is within 1 %;
- the non-silent duration is within 5 %;
- with `--stall`, there is a silent gap;
- KOs said `done ok`.

The exit status is 0 on pass, 1 on a failed check, and 2 on a usage or
QEMU error. Only the Python standard library is needed.

The run takes about 11 s:

```
kos: audiotest: start 440 Hz, 1000 ms, stall 0 ms
kos: hdatone: 440 Hz, 1000 ms at 48000 Hz: 48000 frames written, 48341 played, 978 ms
kos: ring 8 x 1024 frames, 5 wraps, 47 irqs, 0 underruns, 0 fifo errors, 0 descriptor errors
kos: drained, stopped, ring freed, longest writer wait 32 ms
kos: audiotest: done ok
wav: .../audio.wav, 44100 Hz, 42649 frames (967 ms)
wav: peak 12000, 440.00 Hz, 967 ms of sound in 1 segment(s)
audio test: PASS
```

QEMU's `wav` backend resamples to 44.1 kHz. It also loses the last ~30 ms
that are still in its mixing buffer when the stream stops: 1000 ms measures
967–970 ms, and 3000 ms measures 2974 ms. `--stall 400` gives one underrun
and a 256 ms gap.

The checker was also run against wrong expectations and failed each one as
it should: 450 Hz, 1200 ms, and a silent file. With the fw_cfg file but no
HDA card, KOs logs `done FAILED` and keeps running.

## Real hardware (#39, #40)

**Status: blocked. No physical machine has been tested.** Sound on real
hardware is not supported. #39 closed with this section as its documented
block; #40 waits for a machine.

KOs cannot yet run on a typical PC far enough to test sound. What stops it
today:

| What | Why it blocks |
|---|---|
| **Boot** | `mykernel.iso` boots through BIOS only: its El Torito catalogue has no EFI image. A UEFI-only machine needs CSM (legacy boot) turned on. |
| **Disk** | Only an ATA/IDE driver exists, no AHCI. A SATA disk in AHCI mode, and a USB stick, are not seen, so the FAT32 disk with the programs, the users and the sounds is missing. |
| **Keyboard and mouse** | USB supports UHCI only, not EHCI or xHCI. A USB keyboard works only if the firmware emulates PS/2. |
| **Sound card** | The driver takes PCI class 04, subclass 03 (HD Audio). Many recent Intel laptops route sound through a DSP (SST/SOF) instead: that needs a different driver, not this one. |
| **Codec quirks** | Codecs that need vendor verbs, coefficients or GPIO to power an amplifier get a route but stay silent (see "Output route"). |

**What already works without a disk.** The kernel logs the controller, the
codecs and the chosen route while it boots (see "What the log shows").
The internal diagnostic prints the full data; `hdainfo` only reports safe PCM output metadata. When nothing matches, the
driver logs why and boot goes on:

- no controller (checked in QEMU);
- a controller with no codec (checked in QEMU);
- a codec with no usable analog output (host test `test_hda_path`).

**Choosing a machine (#39).** Look for one with all of these:

- classic HD Audio: PCI class `0x0403`, with no SOF/SST DSP;
- an analog line-out or headphone jack;
- legacy BIOS boot, or UEFI with CSM;
- SATA that can be set to IDE/compatibility mode;
- a PS/2 keyboard, or a firmware that emulates one.

Desktops from before about 2015 usually fit.

**Testing on it (#40).**

1. Write `mykernel.iso` to a CD or a USB stick (the ISO is hybrid).
2. Boot it and note the `hda.*` and `codec` lines of the boot log.
3. Copy `disk.img` to an IDE-mode disk. Then play a tone, a WAV, stop, and
   play again, starting at a low volume.

Record:

- the PCI ID and the codec ID;
- the quirks needed;
- the exact step where it fails, if it does.

Do not declare support for anything beyond that machine.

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

`test_hda_stream.cpp` adds a DMA engine to `FakeController`. It plays
48 kHz from the BDL in host memory, with a 256-byte FIFO ahead of LPIB, and
records every sample sent to the codec. `FakeDma` poisons freed pages and
counts every read of them by the engine. The writer sends a counter, so the
played samples must be 1, 2, 3, ... with silence only in between. The tests
cover:

- the descriptor programming (BDL, CBL, LVI, format, tag, zeroed pages);
- a tone over 11 laps of the ring, with every sample played once and in
  order;
- underruns:
  - two gaps: silence, then recovery, one underrun per gap;
  - a writer late by less than the FIFO;
- missed interrupts (polling alone);
- the writer never overwriting unplayed data;
- stopping:
  - a clean stop, with no DMA afterwards;
  - a stop that needs a stream reset;
  - an unstoppable engine whose memory is kept;
- errors:
  - a descriptor error;
  - a FIFO error;
- every allocation failure in `Open`, and a stuck stream reset;
- end of data;
- the IRQ taking the lock and ignoring interrupts that are not its own;
- rewinding (#35): taking back unfetched data and writing it again plays
  every sample once, never inside the FIFO or the kept margin, never before
  an underrun gap.

Mutating `hda_stream.cpp` showed:

- all 28 mutations are detected, among them the IOC bit, CBL, LVI, the tag,
  both zeroings, the underrun rules, the FIFO, the write limit, the
  acknowledge, the quarantine and the stream reset;
- an earlier catch-up limit on cleared periods survived mutation: that code
  could never run, so it was deleted.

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
