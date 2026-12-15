# Playing Ogg Vorbis: `playogg` (#38)

`playogg` is a program, not part of the kernel. It reads an Ogg Vorbis file
from the FAT32 disk one page at a time, decodes it in the program and plays
the PCM through the audio API ([`<kos/audio.h>`](audio_api.md)). The kernel
only ever sees PCM.

```
playogg FILE.OGG        play it; Esc or q stops it
playogg -i FILE.OGG     only read its headers and show its format
playogg -t FILE.OGG     decode the whole file without playing: checks every
                        page and measures the CPU time decoding takes
playogg -q FILE.OGG     play it without the progress lines
```

It prints the format, the title and artist from the file's comments, and
the decoder's memory. While it plays it prints a progress line every 10 s;
at the end it prints the frames played, the underruns and the CPU time it
used. The exit code is 0 when the file was played (or checked) to the end,
1 on an error, and 2 when it was stopped.

Try it with the test tune: `playogg /usr/share/sounds/faro.ogg`.

## Why Vorbis, and why it needed #84

The issue asked for Ogg Vorbis, or another format if its size, memory or CPU
cost justified it. Vorbis fits all three (numbers below), so it stayed:

- **Decoder:** [stb_vorbis](https://github.com/nothings/stb) 1.25. It is a
  single file, in the public domain or under MIT (the reader's choice), with
  no dependencies. It is kept unmodified in `application/ogg/stb_vorbis.c`.
- **Floating point:** stb_vorbis computes in `float`. KOs did not save the
  x87 FPU state between threads, so two programs computing in floating point
  corrupted each other. #84 fixed that first (see
  [processes](processes.md#floating-point)).
- **The alternative:** Tremor, Xiph's integer decoder, would have avoided
  floating point. But it is a multi-file library to port, and it expects
  `malloc`, which KOs programs do not have.

## What it plays

- **Format:** Ogg Vorbis I, mono or stereo, at 44100 or 48000 Hz. The audio
  service converts 44.1 kHz to the device's rate (#36).
- **Refused, with the reason:** other rates (for example 22050 Hz) and more
  than two channels. These are checked after the headers and before a stream
  is opened.
- **One logical stream:** the first stream of the file is played. Bytes
  after its last page are ignored, so in a chained file (several songs one
  after another) only the first song plays. A multiplexed file (Vorbis with
  video, or with an Ogg Skeleton) is refused.
- **Headers:** the three Vorbis headers must fit together in the 192 KiB
  window. A comment header holding a large embedded cover picture does not
  fit, and the file is refused as "too large for the decoder".

| Message | Examples |
|---|---|
| `not an Ogg file` | empty file, no `OggS` page at the start, first page not starting a stream |
| `not Ogg Vorbis` | an Ogg stream of another codec (Opus, FLAC...), more than one stream |
| `damaged` | a page whose CRC does not match, a missing page (the sequence number jumps), a bad page header, a Vorbis header or packet stb_vorbis refuses |
| `truncated` | the file ends inside a page, or before the stream's last page |
| `unsupported format` | 22050 Hz, 3 channels |
| `cannot open it` | the file does not exist |

## How it decodes

The code is in `application/ogg/`:

| File | Role |
|---|---|
| `vorbis_dec.h`, `vorbis_dec.c` | The decoder the program calls: `vd_open`, `vd_decode`, `vd_close`. It holds the page reader and checker, and calls stb_vorbis |
| `stb_vorbis.c` | stb_vorbis 1.25, unmodified, built with `STB_VORBIS_NO_STDIO`, `NO_PULLDATA_API` and `NO_INTEGER_CONVERSION` |
| `kos_math.h` | `sin`, `cos`, `exp`, `log`, `pow`, `floor`, `ldexp` on the x87 |
| `shim/` | The few libc headers stb_vorbis includes. The decoder is built with `-nostdinc`, so no host header gets in. `memcpy` and the others come from KOs's libc. `malloc` is a stub that fails, and `qsort` is a heapsort |

The program supplies a function that reads bytes at an offset
(`kos_readfile_at`). The decoder then works one page at a time:

1. **Read and check a page.** It reads one Ogg page and checks:
   - the capture pattern `OggS`, version 0;
   - the CRC;
   - the serial number, which must be the first page's;
   - the sequence number, which must be the previous page's plus one;
   - that only the first page starts a stream.

   Only a page that passes all checks goes into the window.
2. **Decode a packet.** stb_vorbis's push API decodes one packet at a time
   from the window. When the next packet is not all there yet, the decoder
   reads one more page.
3. **Convert.** The packet's float samples are converted to interleaved
   16-bit PCM. Values are rounded to nearest and clamped. A program asks for
   any number of frames; whatever is left over waits for the next call.
4. **End.** After the page marked last, the stream ends.

**On an error:**
- the decoder closes itself and returns the reason and the byte where it
  stopped;
- `playogg` calls `kos_audio_stop` and `kos_audio_close` (the output is
  silenced at once and given back), prints how far it got and exits with 1;
- the next program can play straight away.

Nothing from a page that failed a check is ever decoded or played.

**Memory** is fixed and static, the same for a 10 KB file and a 100 MB one:

| Block | Size |
|---|---|
| Window of checked pages | 192 KiB |
| Decoder tables (stb_vorbis's `alloc_buffer`) | 512 KiB, of which the test tune uses 188 KiB (setup 186 KiB, scratch 4 KiB) |
| One packet of PCM | 16 KiB |
| Audio stream queue (in the service) | ½ s of sound |

**Size:** `playogg.elf` is 89 KB (68 KB of code, of which stb_vorbis is most),
under the 256 KB limit for programs. Its static memory (753 KB) is not in
the file.

## Measured in QEMU

Measured with QEMU's TCG (emulated CPU, no KVM), 2 CPUs, Intel HDA captured to
a WAV at 48 kHz. CPU time is the program thread's own `runtime`.

| File | Result | CPU time |
|---|---|---|
| `faro.ogg`, 24 s, 48 kHz stereo, 158 KB (WAV: 4.5 MB) | played, 1 152 000 frames, 0 underruns | 8.8 s (37 % of one emulated CPU) |
| `faro.ogg` with `-t` | decoded 1 152 000 frames | 8.9 s |
| 8 s at 44.1 kHz stereo, 53 KB | played, 352 800 frames, 0 underruns | 4.6 s |
| 2 s at 48 kHz stereo | played three times in a row, 0 underruns | 0.8–1.0 s each |

- **Startup cost:** most of a short file's CPU time goes on reading the
  setup header, so short files cost proportionally more.
- **Real hardware:** without emulation the CPU time is a small fraction of
  these figures.

**The sound is the song.** The capture of `faro.ogg` was compared with the
PCM the file was encoded from (`make_ogg.py compare`):

- Offset 0, and an SNR of 30.1 dB over the whole song, as expected for
  Vorbis at quality 0.4.
- The last 1742 frames are missing from the capture. QEMU drops what it
  still buffers when the stream stops (see "The end of a sound" in
  [`playwav`](playwav.md)); `playogg` reports all 1 152 000 frames played.

**Damaged and cut files.** Each file from `make_ogg.py broken` fails with its
reason:

- The files damaged in the middle of the audio (`BADCRC`, `BADSEQ`, `TRUNC`)
  stop at 0:11.1, the page before the damage.
- `NOEOS` (the last page missing) plays to 0:23.2, then fails as truncated.
- `audiodemo play` right afterwards plays at once.
- `free` shows the same frames and kernel heap after three plays and a
  damaged file as after the first play.

## Tests

`cmake --build <build> --target ogg_tests` runs the host tests with
ASan/UBSan (about a minute). They use the test tune and `tests/ogg/short.ogg`
(2 s of it, for the loops):

- **Math:** the x87 functions agree with the host's libm (sin/cos within
  1.1e-16). `floor` restores the control word. The heapsort agrees with
  `qsort`.
- **Exact decoding:** decoding page by page, in blocks of 4096, 1, 7 and
  1000 frames, gives sample for sample what stb_vorbis gives from the whole
  file in memory. The frame count is exact: 1 152 000 and 96 000.
- **Cut files:** a file cut at every page boundary and every 97 bytes
  (217 cuts) is always refused, as truncated or as not Ogg.
- **Damaged bytes:** 4000 single damaged bytes are all refused, 3980 of
  them by the CRC.
- **Damaged pages with a correct CRC:** 3000 pages damaged with the CRC
  recomputed reach stb_vorbis's own checks. 2073 played to the end and 927
  were refused, with no crash and no hang. The decoder opens a good file
  afterwards.
- **Others:** a page removed, a page of another stream, a reader that
  fails, an empty file, a file that is not Ogg, the headers only, and bytes
  after the last page.

## Making test files: `tools/make_ogg.py`

It encodes with the host's libvorbisenc through ctypes, so it needs no
headers and no compiler:

```bash
python3 tools/make_ogg.py song faro.ogg --wav faro.wav    # the test tune and its PCM
python3 tools/make_ogg.py encode song.wav song.ogg --title "Song"
python3 tools/make_ogg.py broken broken/ faro.ogg         # TRUNC, NOEOS, BADCRC, BADHDR, BADSEQ, NOTOGG, EMPTY, RATE22K, CH3
python3 tools/make_ogg.py compare faro.wav capture.wav    # SNR of a QEMU capture against the PCM
MTOOLS_NO_VFAT=1 mcopy -o -i disk.img song.ogg ::/HOME/SONG.OGG   # then: playogg /home/song.ogg
```

**The test tune.** "Faro" (`disk/usr/share/sounds/faro.ogg`) is original.
It was written and synthesised for these tests by `make_ogg.py song`:

- 8 bars in A minor, 100 bpm, 24 s, 48 kHz stereo, 158 KB;
- melody, bass and pad, with a soft click on each beat, fading out over
  the last second;
- its licence is KOs's.

The encoder is not deterministic across libvorbis versions, so the file
in the repository is the reference.
