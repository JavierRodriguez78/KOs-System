# Audio API for applications (`<kos/audio.h>`)

Status: **implemented for one output and one stream at a time (#34)**.
Programs can play through the Intel HDA driver (#29–#33); mixing several
streams (#35) and format conversion (#36) come next. Tracking issue: #27.
How the service works is described in "Implementation" below.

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
| Programs | samples; file formats (WAV, compressed music) are theirs (#37, #38) |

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

The first output is S16LE, 48 kHz, stereo. Mono and 44.1 kHz will be
accepted once the service converts them (#36); a device then lists them in
`rates` and `channels_max`, with no change to the ABI.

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
- **`status`, `stream_info`, `stop`, `close` and the device functions never
  wait.**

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
- Streams of different processes are independent. Once mixing exists (#35),
  they play at the same time.

## Errors

Functions return `KOS_AUDIO_OK` (0) or a non-negative count, or one of:

| Code | When |
|---|---|
| `KOS_AUDIO_E_INVALID` (-1) | null pointer, `struct_size` too small, reserved field not 0, `frames` over `0x7FFFFFFF`, `min_free` out of range |
| `KOS_AUDIO_E_UNAVAILABLE` (-2) | no output device, or no device with that id |
| `KOS_AUDIO_E_NO_MEMORY` (-3) | the stream buffer could not be allocated |
| `KOS_AUDIO_E_LIMIT` (-4) | more than `KOS_AUDIO_MAX_STREAMS` (4) streams in the process, or the device is full |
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
  to its own.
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
| Per-stream volume (#35) | a new function, e.g. `kos_audio_set_volume`, appended to the syscall table |
| Mono and 44.1 kHz (#36) | the device lists them in `channels_max` and `rates`; no new types |
| More sample formats | new `KOS_AUDIO_FORMAT_*` values and bits |
| Recording, more devices | new `KOS_AUDIO_DEV_*` flags and `desc.flags` bits |

Programs still run in ring 0: the API organises access to the sound
hardware, it does not isolate programs from one another.

## Implementation (#34)

**Files:**

| File | Role |
|---|---|
| `include/audio/audio_service.hpp`, `src/audio/audio_service.cpp` | The service: handles, validation, queues, states, waiting. No kernel dependencies |
| `include/audio/audio_kernel.hpp`, `src/audio/audio_kernel.cpp` | Kernel side: locks, clock, heap, the HDA backend, the `audiod` thread, the syscall table entries |
| `src/lib/syscall_app_stubs.cpp`, `src/lib/syscall_table_init.cpp` | `kos_audio_*` in programs → the table at `0x00100000` → the service |
| `application/audiodemo.c` | Demo and conformance checks (`audiodemo`) |
| `tests/audio/test_audio_service.cpp` | Host tests (`audio_tests`) |

**Threads:**

- **Program threads** call the API. They validate the arguments, copy the
  frames into the stream's queue (a ring of `buffer_frames`) and wait by
  sleeping 2 ms at a time. The copy runs under a spin lock, at most 4096
  frames per hold.
- **`audiod`**, a kernel thread, calls `Service::Pump()` every 2 ms while a
  stream plays (20 ms when idle). Each step:
  - moves queued frames into the hardware ring (170 ms) until it is full,
    because the next step may come 60–80 ms late under QEMU;
  - widens mono to stereo;
  - opens, starts and drains the hardware stream.
- **Stop and close** silence the hardware in the caller's thread: they mute
  the output and stop its DMA before returning. That is why a stop is heard
  at once.

The service never sleeps holding the spin lock. A hardware lock
(`xchg`-based, sleeping) serialises the pump and stops, because the codec
commands are not thread-safe.

**Counters:**

- `played` counts the program's frames the hardware has played. The driver
  reports what it has not played yet without the underrun silence
  (`OutputStream::UnplayedFrames`).
- `underruns` counts the gaps the hardware played silence in.
- `delay_frames` is the queue plus what the hardware still holds.

**Limits for now:**

- One stream open on the device at a time. A second open, from any process,
  gets `KOS_AUDIO_E_LIMIT`; mixing is #35.
- The device's own rate only (48 kHz on QEMU); 44.1 kHz needs conversion
  (#36). Mono is accepted and widened.
- The default buffer is 8192 frames and the default start is one period
  (1024 frames).

**Sharing the output.** `hdatone` and the service each claim the output
first (`HdaDriver::OutputClaim`). While a program plays, `hdatone` answers
"the output is in use". If `hdatone` is playing when a program starts, that
program's stream goes to `ERROR`.

**Process exit.** `kernel_app_exit_cleanup` calls
`kos::audio::ProcessExit(pd)`. It closes the streams of that address space,
discarding their sound, and logs
`audio: closed stream(s) left open by an exiting process`.

**Checks.** Programs run in ring 0, so the service does not try to protect
memory. It refuses null pointers, sizes and reserved fields as the contract
says, frame counts over `0x7FFFFFFF`, and data buffers that wrap past 4 GiB.

### Tests

`cmake --build <build> --target audio_tests` runs 18 host tests with
ASan/UBSan. They use a simulated clock: sleeping advances it, runs the pump
every 2 ms (60 ms in one test) and lets a fake device play 48 frames per ms
while recording every frame. The writer sends a counter, so lost, repeated
or reordered frames are caught. A hook plays "another thread" at a chosen
moment. The tests cover:

- no device, device info, open validation and negotiation, clamps;
- handles of other processes, stale handles, the device limit;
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

Every one of 39 deliberate breakages of `audio_service.cpp` fails a test,
except three that change nothing (equivalent mutants):

- a `timeout == 0` shortcut that the timeout check that follows also covers;
- `ProcessExit` gathering every stream, which only closes its own because
  of the owner lookup after it;
- an extra stop condition in `wait`. A stop empties the queue, so the wait
  returns anyway; that condition was removed.

`audiodemo` in QEMU (`hda-duplex`, captured to a WAV) gives
`55 passed, 0 failed`, both on the desktop and from the text-mode console:

- 1.5 s of 440 Hz is played and drained: 72000 frames in about 1530 ms,
  0 underruns;
- a stop cuts an 880 Hz tone after about 275 ms and nothing more plays;
- a child process cannot use the parent's stream;
- a child that exits with its stream open has it closed for it.

The WAV holds exactly the 440 Hz tone and the cut 880 Hz tone. Without a
sound card, `audiodemo` reports 0 devices, `open` returns
`KOS_AUDIO_E_UNAVAILABLE`, and it passes.

## Out of scope for now

Microphone and recording, HDMI, USB Audio, Bluetooth, and devices that need
an Intel SST/SOF DSP (see #27).
