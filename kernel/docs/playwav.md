# Playing WAV files: `playwav` (#37)

`playwav` is a program, not part of the kernel. It reads a WAV file from the
FAT32 disk, block by block, and plays it through the audio API
([`<kos/audio.h>`](audio_api.md)).

```
playwav FILE.WAV        play it; Esc or q stops it
playwav -i FILE.WAV     only check it and show its format
playwav -q FILE.WAV     play it without the progress lines
```

It prints the format and length, a progress line every 10 s, and at the end
the frames played and the underruns. The exit code is 0 when the file was
played (or checked) to the end, 1 on an error, and 2 when it was stopped.

## What it plays

16-bit PCM, mono or stereo, at 44100 or 48000 Hz:

- The audio service converts the rate the sound card does not use (#36).
- It widens mono to both channels.
- `WAVE_FORMAT_EXTENSIBLE` is accepted when its subformat is PCM with 16-bit
  samples, even if fewer bits are valid.

Anything else is refused, with the reason:

| Message | Examples |
|---|---|
| `not a WAV file` | no `RIFF` ... `WAVE` header |
| `truncated` | the RIFF size, or a chunk, goes past the end of the file |
| `invalid WAV` | a chunk past the RIFF size, no `fmt ` or `data` chunk, two of them, a `fmt ` chunk too short, block align or byte rate that disagree with the format, data that is not a whole number of frames |
| `unsupported format` | 8, 24 or 32-bit samples, float, ADPCM or MP3 in WAV, 3 or more channels, other rates |
| `cannot open it` | the file does not exist |

## How it reads

The parser (`kernel/application/wav_parse.h`) reads only the headers. It
checks them against the real file size and stops at the first error:

- It walks the chunks inside the RIFF size. Each chunk of odd size is
  followed by a pad byte. Unknown chunks (`LIST`, `fact`, `id3 `...) are
  skipped. The `data` chunk may come before `fmt `.
- It reads at most 40 bytes at a time and never the sound itself.

Then `playwav` reads the `data` chunk in 16 KiB blocks with
`kos_readfile_at()` and writes each block to the stream. Its memory does not
depend on the file's size:

- the 16 KiB block;
- the stream's queue, about 330 ms of sound (`rate / 3` frames);
- the queue's mixer history.

A 34 MB file and a 10 KB file use the same memory. When the file ends it
drains the stream, still listening for Esc.

**Stopping** (Esc or q, while it plays or drains) calls `kos_audio_stop`,
which silences it at once, and `kos_audio_close`, which gives the output
back. The next program can play straight away.

## Reading part of a file: `kos_readfile_at`

```c
int32_t kos_readfile_at(const int8_t* path, uint32_t offset,
                        uint8_t* buf, uint32_t len, uint32_t* size);
```

This function is added to the program API table (`<lib/libc/stdio.h>`) for
`playwav`:

- **What it reads:** up to `len` bytes from byte `offset` of the file.
- **Return value:** the bytes read, 0 at or past the end, or -1 if the file
  is missing or cannot be read.
- **`size`:** when it is not null, it receives the file's size. A call with
  `len = 0` only asks for the size.
- **Paths:** relative paths start at the current directory, as with
  `kos_readfile`.
- **Old kernels:** the function was appended to the table, so programs built
  before it still run. A program that uses it on an older kernel gets -1.

In FAT32 (`FAT32::ReadAt`):

- **Cluster walk:** it walks the cluster chain to the cluster that holds
  `offset`.
- **Reading in order:** it remembers where the last read of a file stopped,
  so reading forward does not walk the chain from the start each time. Any
  write, rename, removal or new directory on the disk forgets that position.
- **Short chains:** a chain shorter than the size the directory gives is an
  error.
- **Locking:** calls go through the filesystem lock, as every other file
  call does.

FAT16 does not implement it yet: there it returns -1.

## Tests

`cmake --build <build> --target wav_tests` runs 7 host tests of the parser
with ASan/UBSan. The files are built in memory:

- **Valid files:** stereo and mono, chunks in any order, odd chunks with and
  without their pad byte, bytes after the RIFF size, empty data, and
  `WAVE_FORMAT_EXTENSIBLE`.
- **Cut short:** a valid file cut at every length from 0 to its size is
  refused every time, as not a WAV or as truncated.
- **Bad sizes and chunks:** each size, chunk and field that does not agree,
  and each format it does not play.
- **Short reads:** reads that come back short, as when a file shrinks.
- **Random damage:** 200 000 files with random damage to their headers or
  length. There is never a crash, and any file accepted has its data inside
  the file and a coherent format.

**Deliberate breakages.** 25 breakages of the parser were tried. 22 fail a
test, or crash under UBSan with a division by zero (the checks of the
channels and of a missing `fmt ` are there to prevent it). Two checks were
found unnecessary and removed: a clamp of the pad byte, and the valid-bits
check of the extensible format. The one left is equivalent: without the
check of a RIFF size under 4, such a file still fails as "no fmt chunk".

## The startup sound

`/usr/share/sounds/startup.wav` (`disk/usr/share/sounds/` in the repository)
is a 2.4 s chime, 48 kHz stereo, 450 KiB:

- four soft, bell-like notes rising G4–C5–E5–G5 over a quiet C3/C4 pad;
- the notes spread from left to right;
- peak at −6 dBFS, and it fades to silence at the end.

It is original, synthesised by `tools/make_wav.py chime`, which writes it
again identically. Play it with `playwav /usr/share/sounds/startup.wav`.
Nothing plays it at boot yet.

[`tools/make_wav.py`](../../tools/make_wav.py) makes test files:

- `tone` writes a tone at any rate, mono or stereo, of any length. With
  `--counter`, it writes a frame counter in the right channel.
- `broken` writes the broken files from the table above.
- `compare` checks that a 48 kHz capture from QEMU holds the counter file's
  samples exactly and in order.

**In QEMU** (Intel HDA, captured with `-audiodev wav,...,out.frequency=48000`):

- **3-minute file** (48 kHz stereo, 34.5 MB, `LONG.WAV`): played with
  0 underruns. `make_wav.py compare` finds 8 638 812 frames captured exactly
  and in order, through about 67 500 FAT32 clusters (512 bytes each on
  KOs's disk image). Without the remembered position, every block would
  walk the chain from the start.
- **44.1 kHz mono file** (`MONO44.WAV`, 20 s of 1000 Hz): played with
  0 underruns and converted to 48 kHz. The capture equals the reference
  conversion sample for sample.

  One of four converted plays had about 940 frames (20 ms) missing in the
  middle, with no underrun counted, and this could not be reproduced.
  Repeats of the same file, and a 44.1 kHz stereo file with a counter, were
  exact. A hiccup in QEMU's capture is the likely cause; not confirmed.
- **Broken files:** each is refused with the message in the table.
- **Stopping:** Esc stopped `LONG.WAV` at 0:05.8. `audiodemo play` then
  played at once, and `free` showed the same heap and frames before and
  after.
- **The end of a sound:** the last 1188 frames (25 ms) never reach the
  capture. This is the same in every run, at 48 kHz and 44.1 kHz, and with
  `audiodemo` too. The device is closed as soon as the controller's
  position reaches the end of the data, and QEMU drops what it still
  buffers at that moment. Keeping the stream running a few periods longer
  would let it out. That is a change to the service's drain (#34), left for
  later.
