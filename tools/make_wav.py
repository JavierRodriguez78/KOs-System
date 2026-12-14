#!/usr/bin/env python3
"""Make WAV files to test playwav (#37), good and broken.

  make_wav.py tone OUT [--rate 48000] [--channels 2] [--seconds 3] [--hz 440]
                       [--counter] [--amp 8000]
  make_wav.py chime OUT       KOs's startup sound (disk/usr/share/sounds/startup.wav):
                              a soft rising bell arpeggio, 48 kHz stereo, 2.4 s
  make_wav.py broken DIR      writes TRUNC.WAV, BADSIZE.WAV, HALFFRM.WAV,
                              PCM8.WAV, FLOAT.WAV, RATE22K.WAV, NOTWAV.WAV
  make_wav.py compare SRC CAPTURE
                              checks that the sound captured from QEMU
                              (48 kHz stereo) is SRC's samples, in order

--counter puts a frame counter in the right channel (stereo only): the left
channel is the tone, so it can still be listened to. `compare` uses it to
tell a lost, repeated or reordered block from a good one.

Only the Python standard library is used. Exit status 0 on success.
"""
import argparse
import math
import os
import struct
import sys
import wave


def header(rate, channels, bits, data_bytes, tag=1):
    block = channels * bits // 8
    fmt = struct.pack('<HHIIHH', tag, channels, rate, rate * block, block, bits)
    return (b'RIFF' + struct.pack('<I', 4 + 8 + len(fmt) + 8 + data_bytes) + b'WAVE' +
            b'fmt ' + struct.pack('<I', len(fmt)) + fmt + b'data' + struct.pack('<I', data_bytes))


def tone_frames(rate, channels, frames, hz, amp, counter, start=0):
    """Frames start..start+frames-1 of the tone (and of the counter)."""
    step = 2 * math.pi * hz / rate
    out = bytearray()
    for i in range(start, start + frames):
        x = int(round(amp * math.sin(step * i)))
        if channels == 1:
            out += struct.pack('<h', x)
        else:
            out += struct.pack('<hh', x, ((i & 0xFFFF) ^ 0x8000) - 0x8000 if counter else x)
    return bytes(out)


def tone(args):
    frames = int(args.rate * args.seconds)
    data_bytes = frames * args.channels * 2
    with open(args.out, 'wb') as f:
        f.write(header(args.rate, args.channels, 16, data_bytes))
        chunk = args.rate * 10                            # 10 s at a time: little memory
        for start in range(0, frames, chunk):
            f.write(tone_frames(args.rate, args.channels, min(chunk, frames - start),
                                args.hz, args.amp, args.counter, start))
    print('%s: %d Hz, %d ch, %.1f s, %d bytes' % (args.out, args.rate, args.channels, args.seconds, 44 + data_bytes))
    return 0


def chime(args):
    """An original startup chime: four bell-like notes rising G4-C5-E5-G5
    over a quiet C3/C4 pad, spread from left to right, then a fade to 0."""
    rate, seconds = 48000, 2.4
    n = int(rate * seconds)
    notes = [(392.00, 0.00, 0.30), (523.25, 0.13, 0.55), (659.25, 0.26, 0.80), (783.99, 0.39, 0.62)]
    # (partial ratio, level, decay time in s): the higher ones fade sooner
    partials = [(1.0, 1.00, 1.10), (2.0, 0.30, 0.55), (3.0, 0.10, 0.30), (4.16, 0.05, 0.18)]
    left = [0.0] * n
    right = [0.0] * n
    for hz, start, pan in notes:
        s0 = int(start * rate)
        gl, gr = math.cos(pan * math.pi / 2), math.sin(pan * math.pi / 2)
        for i in range(s0, n):
            t = (i - s0) / rate
            attack = 0.5 - 0.5 * math.cos(math.pi * min(t / 0.012, 1.0))   # 12 ms, no click
            vl = vr = 0.0
            for ratio, level, decay in partials:
                a = level * math.exp(-t / decay)
                if a < 1e-5:
                    continue
                vl += a * math.sin(2 * math.pi * hz * ratio * t)
                vr += a * math.sin(2 * math.pi * (hz * ratio + 0.7) * t)     # a little width
            left[i] += attack * gl * vl
            right[i] += attack * gr * vr
    for i in range(n):                                    # the pad: C3 + C4, swelling and fading
        t = i / rate
        env = math.sin(math.pi * min(t / seconds, 1.0)) ** 2 * 0.06
        pad = env * (math.sin(2 * math.pi * 130.81 * t) + 0.5 * math.sin(2 * math.pi * 261.63 * t))
        left[i] += pad
        right[i] += pad
    fade = int(0.35 * rate)                               # the last 350 ms go smoothly to 0
    for k in range(fade):
        g = 0.5 + 0.5 * math.cos(math.pi * (k + 1) / fade)
        left[n - fade + k] *= g
        right[n - fade + k] *= g
    peak = max(max(abs(v) for v in left), max(abs(v) for v in right))
    scale = 0.5 * 32767 / peak                            # peak at -6 dBFS: pleasant, not loud
    data = bytearray()
    for l, r in zip(left, right):
        data += struct.pack('<hh', int(round(l * scale)), int(round(r * scale)))
    with open(args.out, 'wb') as f:
        f.write(header(rate, 2, 16, len(data)) + bytes(data))
    print('%s: startup chime, %d Hz stereo, %.1f s, %d bytes' % (args.out, rate, seconds, 44 + len(data)))
    return 0


def broken(args):
    os.makedirs(args.dir, exist_ok=True)
    good = tone_frames(48000, 2, 4800, 440, 8000, False)            # 0.1 s
    files = {
        # cut in the middle of the data: RIFF and data sizes past the end
        'TRUNC.WAV': (header(48000, 2, 16, len(good)) + good)[:44 + len(good) // 2],
        # the RIFF size says less than the chunks hold
        'BADSIZE.WAV': bytearray(header(48000, 2, 16, len(good)) + good),
        # data size not a whole number of frames
        'HALFFRM.WAV': header(48000, 2, 16, len(good) + 2) + good + b'\0\0',
        'PCM8.WAV': header(48000, 2, 8, 9600) + bytes(9600),
        'FLOAT.WAV': header(48000, 2, 32, 19200, tag=3) + bytes(19200),
        'RATE22K.WAV': header(22050, 2, 16, 8820) + bytes(8820),
        'NOTWAV.WAV': b'This is a text file, not a WAV file.\n' * 4,
    }
    struct.pack_into('<I', files['BADSIZE.WAV'], 4, 100)
    for name, data in files.items():
        with open(os.path.join(args.dir, name), 'wb') as f:
            f.write(bytes(data))
        print('%s: %d bytes' % (os.path.join(args.dir, name), len(data)))
    return 0


def compare(args):
    with wave.open(args.src) as s:
        if s.getnchannels() != 2 or s.getsampwidth() != 2:
            print('compare needs a 16-bit stereo source made with --counter')
            return 2
        src = s.readframes(s.getnframes())
        n_src = s.getnframes()
    with wave.open(args.capture) as c:
        if c.getnchannels() != 2 or c.getsampwidth() != 2:
            print('the capture must be 16-bit stereo')
            return 2
        cap = c.readframes(c.getnframes())
    cap_frames = len(cap) // 4
    # QEMU starts recording a little late: find the first captured frame in
    # the source by its counter, then every captured frame must follow it
    first = None
    for i in range(cap_frames):
        l, r = struct.unpack_from('<hh', cap, i * 4)
        if l or r:
            first = i
            break
    if first is None:
        print('FAIL: the capture is silent')
        return 1
    counter = struct.unpack_from('<h', cap, first * 4 + 2)[0] & 0xFFFF
    start = None
    for k in range(counter, n_src, 65536):
        if cap[first * 4:first * 4 + 64] == src[k * 4:k * 4 + 64]:
            start = k
            break
    if start is None:
        print('FAIL: the first captured frames are not in the source')
        return 1
    n = min(cap_frames - first, n_src - start)
    if cap[first * 4:(first + n) * 4] != src[start * 4:(start + n) * 4]:
        for i in range(n):
            if cap[(first + i) * 4:(first + i + 1) * 4] != src[(start + i) * 4:(start + i + 1) * 4]:
                print('FAIL: frame %d of the source (%.3f s) differs in the capture' % (start + i, (start + i) / 48000))
                return 1
    tail = cap[(first + n) * 4:]
    if any(tail):
        print('FAIL: sound after the end of the source')
        return 1
    print('compare: source frames %d..%d (%.1f s of %.1f s) captured exactly, in order%s' %
          (start, start + n, n / 48000, n_src / 48000,
           '' if start + n == n_src else '; the capture stops %d frames early' % (n_src - start - n)))
    return 0 if start + n == n_src else 1


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = p.add_subparsers(dest='mode', required=True)
    t = sub.add_parser('tone')
    t.add_argument('out')
    t.add_argument('--rate', type=int, default=48000)
    t.add_argument('--channels', type=int, default=2, choices=(1, 2))
    t.add_argument('--seconds', type=float, default=3.0)
    t.add_argument('--hz', type=float, default=440.0)
    t.add_argument('--amp', type=int, default=8000)
    t.add_argument('--counter', action='store_true')
    ch = sub.add_parser('chime')
    ch.add_argument('out')
    b = sub.add_parser('broken')
    b.add_argument('dir')
    c = sub.add_parser('compare')
    c.add_argument('src')
    c.add_argument('capture')
    args = p.parse_args()
    return {'tone': tone, 'chime': chime, 'broken': broken, 'compare': compare}[args.mode](args)


if __name__ == '__main__':
    sys.exit(main())
