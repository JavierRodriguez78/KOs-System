# Tools

This folder contains utility scripts used during development. They run on
the host and need only Python 3 and its standard library (`make_ogg.py`
also uses the system's libvorbisenc, through ctypes).

| Script | What it does |
|---|---|
| `audio_test.py` | Audio checks in QEMU: `run` boots the ISO headless with Intel HDA writing to a WAV, has KOs play a tone and checks its frequency and duration (the `audio-test` CMake target). `check` checks a WAV captured before, and `tones` checks that several tones played at once (the mixer) |
| `make_wav.py` | WAV files for `playwav`: `tone` (any rate, mono or stereo, optional frame counter), `chime` (the startup sound, `disk/usr/share/sounds/startup.wav`, written again byte for byte), `broken` (truncated, inconsistent and unsupported files) and `compare` (a 48 kHz QEMU capture against its counter file, sample by sample) |
| `make_ogg.py` | Ogg Vorbis files for `playogg`: `song` (the test tune, `disk/usr/share/sounds/faro.ogg`, and its PCM), `encode` (any 16-bit WAV), `broken` (cut, damaged, other formats) and `compare` (the SNR of a QEMU capture against the PCM). Encodes with the host's libvorbisenc through ctypes |
| `draw_faro_atlas.py` | Paints the original BMP atlas of the Faro de Bruma game (`disk/home/examples/faro-art.bmp`) |
| `gen_worldmap.py` | Generates `kernel/src/ui/world_map_data.cpp` from Natural Earth data (public domain) |
| `analyze_unused.py` | Finds C++ symbols that may be unused (below) |

Examples:

```bash
python3 tools/make_wav.py chime disk/usr/share/sounds/startup.wav
python3 tools/make_wav.py tone song.wav --rate 44100 --channels 1 --seconds 30 --hz 440
python3 tools/make_wav.py broken broken-wavs/
MTOOLS_NO_VFAT=1 mcopy -o -i disk.img song.wav ::/HOME/SONG.WAV   # then: playwav /home/song.wav
python3 tools/audio_test.py run --iso build/mykernel.iso
python3 tools/make_ogg.py song faro.ogg --wav faro.wav
python3 tools/make_ogg.py compare faro.wav output/kos-audio.wav
```

## analyze_unused.py
A heuristic analyzer to find potentially unused C++ symbols (classes, free functions, and methods).

### Usage
Run against the source tree you want to analyze. For the kernel sources:

```bash
python3 tools/analyze_unused.py --root kernel/src
```

Or analyze the whole repo:

```bash
python3 tools/analyze_unused.py --root .
```

Optional threshold (default 0) to include rarely used symbols:

```bash
python3 tools/analyze_unused.py --root kernel/src --min-usages 1
```

### Notes
- This is a heuristic; it may report false positives for templates, macros, virtual dispatch, indirect calls, generated code, etc.
- It only scans files with extensions `.cpp`, `.hpp`, `.h`.

### Environment
- Requires Python 3.8+ (no external packages).
- On Linux:

```bash
python3 --version
python3 tools/analyze_unused.py --root kernel/src
```
