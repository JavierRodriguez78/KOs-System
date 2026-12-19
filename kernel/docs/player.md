# Music Player: `player`

`player` is a program with a window of its own. It plays WAV and Ogg Vorbis
files with the mouse or the keyboard. Open it from the application menu
(**A** → **Music Player**), or from a terminal:

```
player              list WAV/Ogg files in authorized folders
player FILE...      list these files first and play the first one
```

In protected mode the menu uses the bundled Ring 3 player, without opening
a terminal or running `/bin/player.elf`. It lists up to 64 tracks in
`/usr/share/sounds`, `/home/examples`, your private home and its
`music` subdirectory. File arguments use the same permission checks;
disallowed paths report an error rather than falling back to legacy code.

| Part | What it does |
|---|---|
| Header | the song's title and artist (Ogg comments; else the file name) and its format |
| Progress bar | time heard and length. Click or drag it to jump (WAV files) |
| Buttons | previous, play/pause, stop, next |
| Volume bar | click or drag; it starts at 80% |
| List | click a song to play it. The one playing is yellow, with a ▶ |
| Status line | errors in red (a damaged file, no sound card), otherwise the keys |

| Key | Action |
|---|---|
| Space | play/pause (play the selected song when stopped) |
| Enter | play the selected song |
| Up/Down, PgUp/PgDn | select |
| Left/Right | jump 5 s back/forward (WAV files) |
| N / P | next / previous song |
| S | stop |
| + / - | volume ±10% |
| M | mute |
| Esc, close button | close |

At the end of a song the next one starts; after the last one it stops.

## What it plays

The same files as [`playwav`](playwav.md) and [`playogg`](playogg.md),
since it uses their code:

- **WAV:** `wav_parse.h`, then the samples are read straight from the file.
- **Ogg Vorbis:** `ogg/vorbis_dec.h`, which checks every page.

Both are 16-bit, mono or stereo, at 44.1 or 48 kHz. The first four bytes
tell which one a file is (`OggS`), not its name. A file it cannot play shows
the reason in the status line and nothing is played. A file damaged in the
middle plays up to the damage, then stops with the reason.

**Ogg length:** the length of an Ogg file comes from the granule position of
its last page. `player` finds it in the last 16 KiB of the file.

**Jumping is for WAV only.** Ogg Vorbis would need a search through the pages
for the granule position; clicking the bar of an Ogg file says so.

## How it works

It has one thread and one loop:

1. **Events:** it takes the window's events. While playing it does not wait
   for them; when idle it waits up to 100 ms.
2. **Sound:** it decodes and writes to the audio stream what fits without
   waiting (`kos_audio_write` with timeout 0). The protected stream holds at most 8,192 frames.
3. **Screen:** it redraws when something changed, and four times a second
   while playing, for the progress bar.
4. **Wait:** the protected loop yields between writes so it can process window events.

At the end of a file it drains the stream (`kos_audio_drain` with timeout
0, called again each loop) and starts the next song once the drain is done.

**Text** is drawn with the kernel's 8×8 font. `src/graphics/font8x8_basic.cpp`
is linked into every program, and `player` reads `kos::gfx::kFont8x8Basic`
by its symbol name. Bit 0 of each row is the leftmost pixel.

**Pause keeps the sound.** Every frame written also goes into a history
ring (1 s). On pause:

- the player reads how many frames are written but not heard yet
  (`delay_frames`: the queue and what the service already gave the
  hardware);
- in Ring 3 it closes the stream, discarding pending audio; the legacy
  player uses its original stop operation.

On resume it reopens the stream and feeds those frames back from the
history before continuing. Volume and mute in Ring 3 affect only samples
queued by this player; they do not change the device mixer.
The position shown is always the frames written minus that delay.

**Volume** is the stream's (`kos_audio_set_volume`). 100% is unity gain, so
the samples are played unchanged.

**Mouse** events need ABI 2 of `<kos/gfx.h>` (see
[graphics API](gfx_api.md#mouse)). While a button is held on a bar, the bar
follows the pointer even outside the window.

**Memory** is all static:

| Block | Size |
|---|---|
| Window | 732 KiB (520×360 pixels) |
| Pause history | 188 KiB |
| Ogg decoder | 704 KiB |
| PCM block | 16 KiB |

`player.elf` is 102 KB.

## Checked in QEMU

Headless, with QMP clicks and keys, the HDA output captured to a WAV:

- **Starting it:** it opens from the menu entry and from a terminal. It
  lists the files of `/usr/share/sounds` and `/home/music`.
- **Playing:** clicking `faro.ogg` shows "Faro" by "KOs test tune" and the
  progress (0:08 / 0:24). It then plays the next file, the 44.1 kHz Ogg, on
  its own.
- **Exact samples:** a 20 s WAV with a frame counter
  (`make_wav.py tone --counter`) was played at 100% volume and paused twice.
  The capture holds the source's samples exactly, except at the two pauses:
  - a jump of 2049 frames at the first pause, of which about 1188 are
    QEMU's own (it drops what it buffers when the hardware stream stops);
  - small repeats of 27 and 340 frames after the resumes.

  So a resume continues within about 40 ms of where the pause was.
- **Jumping:** a click at three quarters of the bar of a 6 s WAV jumps to
  0:05.
- **N:** goes to the next file.
- **Damaged file:** `BADCRC.OGG` plays up to the damage, then shows
  "a page's CRC does not match" in red and stops.
- **Esc:** closes the window and gives the terminal back.
- **No sound card:** it says so in the status line and still lists and
  opens files.
- **Other programs:** `gfxdemo` (ABI 1) works as before and gets no mouse
  events.
