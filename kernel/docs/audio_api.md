# Audio API for applications (`<kos/audio.h>`)

Status: **implemented for one output, with up to eight streams mixed and
44.1/48 kHz converted (#34–#36)**. Programs play through the Intel HDA
driver (#29–#33), at the same time, each with its own volume, mono or
stereo, at 44.1 or 48 kHz.
Tracking issue: #27. How the service works is described in "Implementation"
below.

An ELF32 program opens a playback stream, writes PCM frames into it and the
audio service plays them. The service copies the frames, so the program can
reuse its buffer as soon as a write returns. It works with or without the
graphical desktop.

Layers, from the hardware up:

| Layer | Knows about |
|---|---|
| Controller driver (Intel HDA, #29–#32) | PCI, MMIO registers, codec verbs, DMA descriptors, interrupts |
| PCM service (#34–#36) | streams, queues, mixing, volume, format conversion |
| `<kos/audio.h>` | handles, frames, formats: nothing below |
| Programs | samples; file formats are theirs: WAV in [`playwav`](playwav.md) (#37), Ogg Vorbis in [`playogg`](playogg.md) (#38) |

The kernel never parses music files.

## What is public

Only `kernel/include/kos/audio.h`. It needs nothing but
`<lib/libc/stdint.h>`. No controller register, DMA address or driver type is
visible to programs. It has no 64-bit types, so kcc programs can use it too.

| Function | Purpose |
|---|---|
| `kos_audio_device_count()` | number of audio devices (0: none) |
| `kos_audio_device_info(i, &info)` | id, formats, rates, channels and preferred format of device `i` |
| `kos_audio_open(&desc, &s)` | open a playback stream on a device (or the default one) |
| `kos_audio_stream_info(s, &info)` | the format, buffer and period the stream got |
| `kos_audio_write(s, data, frames, timeout_ms)` | queue frames; returns how many were queued |
| `kos_audio_status(s, &st)` | state, queued and free frames, frames played, underruns, delay |
| `kos_audio_wait(s, min_free, timeout_ms)` | wait until there is room for `min_free` frames |
| `kos_audio_drain(s, timeout_ms)` | play what is queued, then stop |
| `kos_audio_stop(s)` | discard what is queued and stop now |
| `kos_audio_close(s)` | stop and free the stream |
| `kos_audio_set_volume(s, volume, muted)` | the stream's volume and mute (ABI 2) |
| `kos_audio_get_volume(s, &volume, &muted)` | read them back (ABI 2) |
| `kos_audio_set_master_volume(dev, volume, muted)` | the device's volume and mute, for every stream (ABI 2) |
| `kos_audio_get_master_volume(dev, &volume, &muted)` | read them back (ABI 2) |

A complete program is in `kernel/tests/audio_example.c`: it opens the
default output, writes one second of a 440 Hz tone, drains and closes.

## Units

- **Sample:** one value for one channel. The only format so far is
  `KOS_AUDIO_FORMAT_S16LE`: signed 16-bit little-endian; silence is 0.
- **Frame:** one sample per channel, interleaved (stereo: L, R). All counts
  in the API are frames, never bytes. A frame has `channels × 2` bytes
  (`KOS_AUDIO_FRAME_BYTES(format)`), so `data` in a write holds
  `frames × frame bytes` bytes.
- **Rate:** frames per second, in Hz (`kos_audio_format_t.rate`).
- **Time:** timeouts are in milliseconds. `0` never waits and
  `KOS_AUDIO_FOREVER` (`0xFFFFFFFF`) waits as long as needed.
- **Frames played** since open are a 64-bit count split into `played_lo` and
  `played_hi`. At 48 kHz, 32 bits wrap after about 24 hours.

## Devices and formats

`kos_audio_device_count()` returns 0 when there is no sound card; programs
should then say so and carry on. Each device has a non-zero `id`, the
formats (`KOS_AUDIO_FORMAT_BIT(f)`), rates (`KOS_AUDIO_RATE_*`) and channel
count it offers, and a `preferred` format. One device has
`KOS_AUDIO_DEV_DEFAULT`. Opening `KOS_AUDIO_DEFAULT_DEVICE` (0) picks that
device.

**Negotiation.** `desc.format` is a request:

- A field left 0 takes the device's preferred value, so a request of all
  zeros always gets the device's own format.
- A field that is set must be offered as asked. If it is not, `open` returns
  `KOS_AUDIO_E_UNSUPPORTED`; there is never a silent fallback to something
  else.
- `kos_audio_stream_info()` tells what the stream got. Programs write in that
  format.

The output is S16LE, stereo, at the device's rate (48 kHz on QEMU's HDA).
Streams may be mono (widened to both channels) and at 44.1 or 48 kHz: the
device lists both in `rates`. Its `preferred.rate` is the one it plays at;
other rates are refused (`KOS_AUDIO_E_UNSUPPORTED`).

### Rate conversion (#36)

A stream at the other rate is converted by the service, per stream, before
mixing:

- **Linear interpolation** between two neighbouring frames. Output frame
  `j` is at input position `j × in / out`, kept as an exact fraction (a
  phase from 0 to `out − 1`). There is no rounding drift: 1 s of 44.1 kHz
  becomes exactly 48000 frames, and the pitch is unchanged.
- **The state is kept between writes** (the last frame and the phase), so
  block sizes do not matter: the output is the same, sample for sample, as
  converting the whole sound at once. An underrun keeps it too; the sound
  goes on where it stopped.
- **Drain** plays the last frame out: N frames give `ceil(N × out / in)`
  output frames. **Stop** drops the state with the queue; the next sound
  starts from its own first frame.
- **Counts stay in the stream's own frames:** `queued_frames`,
  `free_frames`, `delay_frames` and `played`. While it plays, `played` is
  an estimate within a frame or two. It never goes back or past what was
  written, and is exact once drained.
- **Tolerance:** linear interpolation slightly softens the top of the
  spectrum (a 10 kHz tone at 44.1 kHz loses about 1.5 dB) and adds a little
  aliasing of the highest frequencies. Duration and pitch are exact.

## Streams

A stream has a buffer of `buffer_frames` frames, its queue:

- `desc.buffer_frames` asks for a size; 0 takes the default, and the size is
  clamped to 256–96000 frames. A bigger buffer survives longer pauses of the
  program. A smaller one has less delay between a write and the sound.
- The service takes frames out of the queue in blocks of about
  `period_frames`.
- `kos_audio_status().delay_frames` estimates how long until a frame written
  now is heard: the queue plus what the hardware still holds.

### States

| State | Meaning |
|---|---|
| `STOPPED` | Not playing. Frames written are queued and wait. |
| `PLAYING` | The service takes frames from the queue. If the queue runs dry, the stream plays silence, counts an underrun and stays `PLAYING`; the next write is heard as soon as it arrives. |
| `DRAINING` | Playing what is queued; becomes `STOPPED` when the queue is empty. |
| `ERROR` | The device failed or went away. Every call except `close` returns `KOS_AUDIO_E_DEVICE`. |

A stream opens `STOPPED` and empty. It starts **by itself** once
`start_frames` are queued: `desc.start_frames`, where 0 means one period.
Prefilling this way avoids an underrun at the start. A drain also starts it,
whatever is queued. After `stop` or a finished drain, the next writes start
it again the same way.

### Drain versus stop

They are deliberately different:

- **`kos_audio_drain()`** keeps the sound. Everything queued is played, then
  the stream stops. Use it at the end of a sound or song, before closing.
- **`kos_audio_stop()`** discards the sound. The queue is emptied and the
  stream goes silent at once; at most the one period already given to the
  hardware may still be heard. Use it for "stop" buttons, seeking or
  skipping. The stream stays open and can be written again.
- **`kos_audio_close()`** stops (discards), then frees the stream. To let a
  sound finish, drain first.

### Several streams, volume and mute

Up to `KOS_AUDIO_DEVICE_STREAMS` (8) streams can be open on the device, from
any processes, and at most `KOS_AUDIO_MAX_STREAMS` (4) in one process. Every
stream that plays is mixed into the device's output: they sound together.

- **Volume** is a linear gain from 0 (silence) to `KOS_AUDIO_VOLUME_UNITY`
  (`0x10000`: the samples as written). Half of it is about -6 dB. It never
  amplifies.
- **Mute** silences a stream and keeps its volume for when it is unmuted.
  A muted stream still plays: its frames are consumed at the device's pace
  and count as played. Use `stop` to pause.
- The **master volume and mute** of the device scale every stream on it,
  from every process. They are shared and last until the system restarts.
  A stream's gain is its own volume times the master volume.
- **Saturation.** The mix is clipped to the 16-bit range: two loud streams
  give flat tops, never a wrap-around to the other sign.
- A change is **heard within about one period**. The service mixes again
  what the hardware has not fetched yet. It applies to the sound from that
  moment, not to the frames written after the call: frames already queued
  play at the new volume.
- A stream opens at unity, not muted.

Streams are independent:

- A stream that starts while others play is heard within about one period.
  It does not wait for the sound already written for the others.
- A program that writes late does not hold the others up. The service
  waits for it only while the hardware still holds about half its ring
  (85 ms). After that it plays the others and that stream gets a gap, which
  counts as one of its underruns.
- Stopping, closing, draining, muting or exiting with a stream open never
  interrupts the other streams.

### Blocking and non-blocking

- **`write`** never takes part of a frame. The data is copied before it
  returns, and it returns how many frames it queued:
  - With timeout 0 it queues what fits now, possibly 0, and never waits.
    This is the non-blocking form.
  - Otherwise it waits for room until all frames are queued or the timeout
    ends, and returns the count queued by then, which may be fewer.
  - With `KOS_AUDIO_FOREVER` it returns only when everything is queued, or
    when the stream is stopped, closed or fails.
- **`wait`** returns the free frames once at least `min_free` are free, or 0
  at the timeout. A stream that is not playing frees no room. Waiting on a
  full `STOPPED` stream therefore only ends at the timeout; prefill up to
  `start_frames` or drain.
- **`drain`** returns `KOS_AUDIO_OK` when the queue has been played. It
  returns `KOS_AUDIO_E_TIMEOUT` if the timeout ends first; the drain goes on,
  and calling `drain` again keeps waiting. Frames written meanwhile are
  played as part of the drain.
- **`status`, `stream_info`, `stop`, `close`, the volume functions and the
  device functions never wait.**

Waiting only sleeps the calling thread. The audio service, interrupts and
the desktop are never held up by a program.

A typical loop writes blocks of about a period with `KOS_AUDIO_FOREVER`, or
polls with `wait` and timeout 0 writes from a frame loop (a game, a demo).

## Concurrency

- Every function may be called from any thread of the process, including
  worker threads, on any CPU.
- Calls on one stream are serialized by the service. Each call sees the
  stream either before or after another call, never halfway.
- Two threads writing to the same stream are safe, but the order of their
  frames is unspecified. Give each stream one writer.
- Another thread may stop or close a stream while a call on it is waiting:
  - A waiting `write` returns the frames queued so far. On close with
    nothing queued, it returns `KOS_AUDIO_E_HANDLE`.
  - A waiting `wait` returns the current free frames on stop, or
    `KOS_AUDIO_E_HANDLE` on close.
  - A waiting `drain` returns `KOS_AUDIO_E_STOPPED` on stop, or
    `KOS_AUDIO_E_HANDLE` on close.
- Streams of different processes are independent and play at the same
  time (mixed).

## Errors

Functions return `KOS_AUDIO_OK` (0) or a non-negative count, or one of:

| Code | When |
|---|---|
| `KOS_AUDIO_E_INVALID` (-1) | null pointer, `struct_size` too small, reserved field not 0, `frames` over `0x7FFFFFFF`, `min_free` out of range, volume over `KOS_AUDIO_VOLUME_UNITY`, mute other than 0 or 1 |
| `KOS_AUDIO_E_UNAVAILABLE` (-2) | no output device, or no device with that id |
| `KOS_AUDIO_E_NO_MEMORY` (-3) | the stream buffer could not be allocated |
| `KOS_AUDIO_E_LIMIT` (-4) | more than `KOS_AUDIO_MAX_STREAMS` (4) streams in the process, or `KOS_AUDIO_DEVICE_STREAMS` (8) on the device |
| `KOS_AUDIO_E_HANDLE` (-5) | stale handle, closed stream, or a stream of another process |
| `KOS_AUDIO_E_UNSUPPORTED` (-6) | format, channels, rate, flag or ABI version not offered |
| `KOS_AUDIO_E_TIMEOUT` (-7) | `drain` timed out (it goes on) |
| `KOS_AUDIO_E_STOPPED` (-8) | `drain` interrupted by `stop` from another thread |
| `KOS_AUDIO_E_DEVICE` (-9) | the device failed: the stream is in `ERROR` |

New codes may be appended. Programs should treat any other negative value as
a failure.

## Handles and lifetime

`kos_audio_stream_t` is an opaque 32-bit value, and `0`
(`KOS_AUDIO_NO_STREAM`) is never valid. A handle works only in the process
that opened the stream and until `kos_audio_close()`. Handles carry a
generation number, so a closed handle is refused even if a new stream reuses
the slot. Streams still open when a process ends are closed for it, which
discards their queued sound.

## ABI rules

As for `<kos/gfx.h>`:

- **Fixed layouts.** Every structure has a fixed size and layout for i386
  ELF32, checked by `_Static_assert` in the header and field by field in
  `kernel/tests/audio_abi_check.c` (build target `audio_abi_check`):

  | Structure | Size |
  |---|---|
  | `kos_audio_format_t` | 12 |
  | `kos_audio_device_info_t` | 84 |
  | `kos_audio_stream_desc_t` | 84 |
  | `kos_audio_stream_info_t` | 48 |
  | `kos_audio_status_t` | 48 |

- **Sizes and versions.** Structures carry `struct_size`, and the open
  descriptor also carries `abi_version`. The service accepts every version up
  to its own. Version 2 (#35) appended the volume functions,
  `KOS_AUDIO_VOLUME_UNITY` and `KOS_AUDIO_DEVICE_STREAMS`; programs built
  for version 1 run unchanged.
- **Append only.** Fields, constants and functions are only ever appended;
  existing ones never move, change size or change meaning.
- **Reserved fields.** Each structure has four `reserved` words: 0 on input
  (else `KOS_AUDIO_E_INVALID`) and 0 on output until a later version uses
  them.
- **Unused flags.** `desc.flags` must be 0 for now; unknown flags return
  `KOS_AUDIO_E_UNSUPPORTED`.

Room left for what is planned, without breaking programs already built:

| Planned | How it fits |
|---|---|
| Mono and 44.1 kHz (#36), done | the device lists them in `channels_max` and `rates`; no new types |
| More sample formats | new `KOS_AUDIO_FORMAT_*` values and bits |
| Recording, more devices | new `KOS_AUDIO_DEV_*` flags and `desc.flags` bits |

Programs still run in ring 0: the API organises access to the sound
hardware, it does not isolate programs from one another.

## Implementation (#34–#36)

**Files:**

| File | Role |
|---|---|
| `include/audio/audio_service.hpp`, `src/audio/audio_service.cpp` | The service: handles, validation, queues, states, waiting, the mixer. No kernel dependencies |
| `include/audio/audio_kernel.hpp`, `src/audio/audio_kernel.cpp` | Kernel side: locks, clock, heap, the HDA backend, the `audiod` thread, the syscall table entries |
| `src/lib/syscall_app_stubs.cpp`, `src/lib/syscall_table_init.cpp` | `kos_audio_*` in programs → the table at `0x00100000` → the service |
| `src/drivers/audio/hda/hda_stream.cpp` | The hardware ring, including `Rewind` for the mixer (see `audio_hda.md`) |
| `application/audiodemo.c` | Demo and conformance checks (`audiodemo`) |
| `tests/audio/test_audio_service.cpp` | Host tests (`audio_tests`) |

**Threads:**

- **Program threads** call the API. They validate the arguments, copy the
  frames into the stream's queue (a ring of `buffer_frames`) and wait by
  sleeping 2 ms at a time. The copy runs under a spin lock, at most 4096
  frames per hold.
- **`audiod`**, a kernel thread, calls `Service::Pump()` every 2 ms while
  the device is open (20 ms when idle). Each step mixes the queues of the
  playing streams into the hardware ring (170 ms) until it is full, because
  the next step may come 60–80 ms late under QEMU. It also opens, starts,
  drains and closes the hardware stream: there is one for all the streams.
- **Stop, close, process exit and volume changes** act in the caller's
  thread, under the hardware lock, so they are heard at once (see
  "Mixing again" below).

The service never sleeps holding the spin lock. A hardware lock
(`xchg`-based, sleeping) serialises the pump, stops and volume changes,
because the codec commands are not thread-safe.

**Mixing.** The mixer works in blocks of up to 1024 frames:

- Each stream gives up to a block from its queue. Mono is widened to stereo
  here. The frames are kept in the stream's *history*, a stereo ring as long
  as the hardware ring (32 KiB at 8192 frames), indexed by device position.
- The block is the sum of each stream's history times its gain
  (`volume × master`, Q16), clipped to 16 bits. Unity gain adds the samples
  unchanged.
- How much to mix: as much as every playing stream has queued, so a
  stream's sound has no holes while its program keeps up. When the hardware
  holds less than half its ring, the mixer goes on with the streams that
  have data. A playing stream left short gets a gap: one underrun, counted
  once until data comes again. A draining stream is never waited for.
- Each stream records the runs of device positions its frames went to (up
  to 8 not yet heard). That gives its own `played` and `delay` even though
  it shares the hardware.

**Mixing again.** The hardware ring is up to 170 ms ahead of what is heard.
Without care, a stop, a new stream or a volume change would only be heard
after it. So the service takes back what the controller has not fetched
(`Backend::Rewind`), keeping one period of margin, and mixes those positions
again from the histories:

- **stop, close or process exit** of one stream while others play: its
  frames are left out (at most the kept period of it is still heard). When
  it is the only stream, the hardware is closed instead, as in #34.
- **a volume or mute change**: everything is mixed again with the new gains.
- **a stream starting**, or coming back after a gap, joins right after the
  kept period, or right after its own last frame. With less queued than
  the span taken back, it fills what it can. It stays "behind" and its next
  write mixes again from where its sound ends, so its sound has no hole.

**Counters, per stream:**

- `played` counts the program's frames the hardware has played. It is
  computed from the stream's runs and the device position, refreshed every
  pump step. A muted stream's frames count too. After a stop with other
  streams playing, the kept period counts as played: it will be heard.
- `underruns` counts the gaps in the stream's own sound, while it was
  `PLAYING`: the mixer went on without it, or the hardware ran dry.
- `delay_frames` is the queue plus everything the hardware holds (any
  stream's sound): a frame written now plays after all of it.

**Limits:**

- 8 streams on the device (`KOS_AUDIO_DEVICE_STREAMS`), 4 per process.
- 44.1 and 48 kHz, converted to the device's rate (see "Rate conversion").
  Mono is accepted and widened.
- The default buffer is 8192 frames and the default start is one period
  (1024 frames). Each stream also takes its history: one heap block of
  queue + 32 KiB.

**Sharing the output.** The internal driver self-test and service each claim the output
first (`HdaDriver::OutputClaim`). The installed `hdatone` uses the ordinary PCM
service and its own stream, never bypasses mixing, and never claims the device directly.

**Process exit.** `kernel_app_exit_cleanup` calls
`kos::audio::ProcessExit(pd)`. It closes the streams of that address space,
discarding their sound, and logs
`audio: closed stream(s) left open by an exiting process`. Other processes'
streams play on.

**Checks.** Programs run in ring 0, so the service does not try to protect
memory. It refuses null pointers, sizes and reserved fields as the contract
says, frame counts over `0x7FFFFFFF`, and data buffers that wrap past 4 GiB.

### Tests

`cmake --build <build> --target audio_tests` runs 38 host tests with
ASan/UBSan. They use a simulated clock: sleeping advances it, runs the pump
every 2 ms (60 ms in two tests) and lets a fake device play 48 frames per ms
while recording every frame. Its `Rewind` takes back from what it has not
played yet. The writer sends a counter, so lost, repeated or reordered
frames are caught. With two streams, each writes its counter on its own
channel, so the mix stays readable. Hooks play "another thread" at a chosen
moment: on the clock, right as a drain ends, or while the mixer works.

The tests cover, for one stream (#34):

- no device, device info, open validation and negotiation, clamps;
- handles of other processes, stale handles, the limits per process and
  per device;
- writes: partial, non-blocking, with a timeout, bad arguments;
- 2 s played and drained with every frame once, including with a service
  thread 60 ms late;
- mono widening, start threshold, `wait`;
- drains: empty, short, timed out, written to meanwhile, restarted, and
  raced by a write right as it ends;
- `stop` silencing at once, with the stream still usable afterwards;
- another thread stopping or closing during `write`, `wait` and `drain`;
- underrun counted and recovered, the delay estimate;
- process exit, device failure, failed open and start, no memory.

And for mixing (#35):

- two programs at once: every frame of each, once and in order, in one
  hardware session and in real time;
- saturation: the sum clipped, never wrapped round;
- volume, mute, master volume and mute, and their arguments. A change is
  heard within a period, and the period of margin is always kept;
- one stream stopped, closed by its process exiting, drained, or muted
  while another plays: the other loses nothing and has no underrun;
- a program that stops writing does not hold the others up, and its gap is
  its own underrun;
- a stream joining while the ring is full is heard within a period. Joining
  with little queued and writing on in small pieces, or writing while the
  mixer works, leaves no hole in its sound;
- eight streams, mono and stereo, with the pump 60 ms late.

And for rate conversion (#36). The writer sends a tone that is never 0 in
blocks of varying odd sizes, and the output is compared, sample for sample,
with the whole sound converted at once:

- 44.1 kHz on a 48 kHz device, 48 kHz on a 44.1 kHz device, and mono:
  exact, 2 s long, every frame played, real time;
- a writer just in time (100 ms ahead, 10 ms at a time): the mixer takes
  the queue to its last frame again and again, with no false underrun;
- an underrun in the middle: the sound goes on with no step;
- stop, then a new sound: it is converted from its own first frame;
- a 44.1 kHz stream joining a 48 kHz one already playing: the 48 kHz one
  loses nothing, and the other is exact;
- `played` checked after every write: never going back, never past what
  was written.

**Deliberate breakages.** In #34, every one of 39 breakages of
`audio_service.cpp` failed a test, except three that change nothing
(equivalent mutants).

For the mixer, 34 breakages were tried and 29 fail a test. Among them:

- no remix on stop, volume, master volume or join;
- no margin;
- no saturation;
- volume, mute or master volume ignored;
- not waiting for slow streams, or waiting too long;
- underruns not counted;
- `played` wrong after a stop;
- a drain that ends before it is heard;
- a stream behind the mix taking frames where they leave a hole.

The five left change nothing that can be observed:

- the device limit, which the 8 slots also enforce;
- the merging of runs: a stream would need more than 8 gaps within one
  ring, and each gap takes half a ring;
- forgetting runs already heard, an optimisation;
- mixing again when the volume did not change;
- a second guard on a joining stream that ran short.

For the converter, 14 breakages were tried: 13 fail a test or hang a drain.
They include rounding, holding the last frame, skipping frames, the frames
available off by one, the state kept after a stop, and the counts in
device frames. The one left, resetting the phase when a sound starts, is
equivalent: the phase is already 0 there.

**In QEMU.** `audiodemo` (`hda-duplex`, captured to a WAV) gives
`90 passed, 0 failed` on the desktop. Besides the #34 checks:

- 1.5 s of 440 Hz is played and drained (72000 frames, 0 underruns), and a
  stop cuts an 880 Hz tone at once;
- a process opens three more streams; a fifth is refused; the volume and
  master volume calls check their arguments and read back;
- three times, `audiodemo` queues 2 s of 440 Hz and runs another program
  meanwhile. That program either plays 660 Hz for 1 s, plays 660 Hz while
  turning itself down, muting and unmuting, or exits with its stream open.
  Each time every frame of the 440 Hz stream is played, with 0 underruns.

`tools/audio_test.py tones audio.wav --hz 440 --hz 660 --together-ms 1500`
on that WAV gives: 440 Hz for 7.4 s, 660 Hz for 1.8 s, both together for
1.8 s, peak 15969 (the two tones add up, unclipped).

Measured in 23 ms windows, the 660 Hz program while it changes its volume
goes from 8000 to 4000 (half), to 0 (muted), and back to 8000. The 440 Hz
program stays at 8000 the whole time.

With #36, `audiodemo` gives `109 passed, 0 failed`. The device lists
44.1 and 48 kHz, the other rate is accepted and keeps it, and 32000 Hz is
refused. A 44.1 kHz program (660 Hz, 1 s) plays while the 440 Hz stream
does, and then 1 s at 44.1 kHz plays in 1103 ms with every frame and no
underrun.

`audiodemo play 1000 2000 44100`, captured at 48 kHz, measures
999.999 Hz. Its largest step between samples is 1080, smaller than the
native 48 kHz tone's (1175): there is no step at block edges.

`tools/audio_test.py run` (the #33 internal driver self-test) still passes.
Without a sound card, `audiodemo` reports 0 devices, `open` returns
`KOS_AUDIO_E_UNAVAILABLE`, and it passes.

## Out of scope for now

Microphone and recording, HDMI, USB Audio, Bluetooth, and devices that need
an Intel SST/SOF DSP (see #27).
