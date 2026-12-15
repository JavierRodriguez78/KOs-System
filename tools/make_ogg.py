#!/usr/bin/env python3
"""Make Ogg Vorbis files to test playogg (#38), good and broken.

  make_ogg.py song OUT.ogg [--wav REF.wav] [--rate 48000] [--seconds 24] [--quality 0.4]
                              an original test tune ("Faro", synthesised here),
                              stereo; --wav also writes the PCM it encoded
  make_ogg.py encode IN.wav OUT.ogg [--quality 0.4] [--title T] [--artist A]
                              encodes a 16-bit PCM WAV
  make_ogg.py broken DIR SRC.ogg
                              writes broken files made from SRC (see BROKEN)
  make_ogg.py compare REF.wav DECODED.wav [--min-snr 15]
                              finds REF inside DECODED (a QEMU capture or a
                              host decode) and measures the signal-to-noise
                              ratio of the decoded sound against it

Encoding uses the system's libvorbisenc, libvorbis and libogg through
ctypes (Debian/Ubuntu: libvorbisenc2, installed with most desktops); no
headers or compiler are needed. Everything else is the Python standard
library. Exit status 0 on success.
"""
import argparse
import ctypes
import ctypes.util
import math
import os
import struct
import sys
import wave

# ---------------------------------------------------------------- libvorbis

class OggPacket(ctypes.Structure):
    _fields_ = [('packet', ctypes.c_void_p), ('bytes', ctypes.c_long), ('b_o_s', ctypes.c_long),
                ('e_o_s', ctypes.c_long), ('granulepos', ctypes.c_int64), ('packetno', ctypes.c_int64)]


class OggPage(ctypes.Structure):
    _fields_ = [('header', ctypes.POINTER(ctypes.c_ubyte)), ('header_len', ctypes.c_long),
                ('body', ctypes.POINTER(ctypes.c_ubyte)), ('body_len', ctypes.c_long)]


def _lib(name, soname):
    path = ctypes.util.find_library(name) or soname
    try:
        return ctypes.CDLL(path)
    except OSError:
        sys.exit('make_ogg: cannot load %s (install libvorbisenc2 / libvorbis0a / libogg0)' % soname)


def _opaque():
    # vorbis_info, vorbis_comment, vorbis_dsp_state, vorbis_block and
    # ogg_stream_state are only passed by pointer: a big zeroed block is enough
    return ctypes.create_string_buffer(16384)


def encode(channels, rate, frames, out_path, quality=0.4, tags=(), serial=0x4B4F5321):
    """frames: list of per-channel sample lists (int16). Writes OUT_PATH."""
    ogg = _lib('ogg', 'libogg.so.0')
    vorbis = _lib('vorbis', 'libvorbis.so.0')
    enc = _lib('vorbisenc', 'libvorbisenc.so.2')
    vorbis.vorbis_analysis_buffer.restype = ctypes.POINTER(ctypes.POINTER(ctypes.c_float))
    enc.vorbis_encode_init_vbr.argtypes = [ctypes.c_void_p, ctypes.c_long, ctypes.c_long, ctypes.c_float]

    vi, vc, vd, vb, os_ = _opaque(), _opaque(), _opaque(), _opaque(), _opaque()
    vorbis.vorbis_info_init(vi)
    if enc.vorbis_encode_init_vbr(vi, channels, rate, quality) != 0:
        sys.exit('make_ogg: libvorbisenc refuses %d channels at %d Hz' % (channels, rate))
    vorbis.vorbis_comment_init(vc)
    for k, v in tags:
        vorbis.vorbis_comment_add_tag(vc, k.encode(), v.encode())
    vorbis.vorbis_analysis_init(vd, vi)
    vorbis.vorbis_block_init(vd, vb)
    ogg.ogg_stream_init(os_, serial)
    out = bytearray()
    page = OggPage()

    def flush(fn):
        while fn(os_, ctypes.byref(page)):
            out.extend(ctypes.string_at(page.header, page.header_len))
            out.extend(ctypes.string_at(page.body, page.body_len))

    h, hc, hcode = OggPacket(), OggPacket(), OggPacket()
    vorbis.vorbis_analysis_headerout(vd, vc, ctypes.byref(h), ctypes.byref(hc), ctypes.byref(hcode))
    for p in (h, hc, hcode):
        ogg.ogg_stream_packetin(os_, ctypes.byref(p))
    flush(ogg.ogg_stream_flush)              # the headers on pages of their own

    op = OggPacket()
    n = len(frames[0])
    pos, chunk = 0, 4096
    while True:
        take = min(chunk, n - pos)
        if take > 0:
            buf = vorbis.vorbis_analysis_buffer(vd, take)
            for c in range(channels):
                dst, src = buf[c], frames[c]
                for i in range(take):
                    dst[i] = src[pos + i] / 32768.0
        vorbis.vorbis_analysis_wrote(vd, take if take > 0 else 0)
        pos += max(take, 0)
        while vorbis.vorbis_analysis_blockout(vd, vb) == 1:
            vorbis.vorbis_analysis(vb, None)
            vorbis.vorbis_bitrate_addblock(vb)
            while vorbis.vorbis_bitrate_flushpacket(vd, ctypes.byref(op)):
                ogg.ogg_stream_packetin(os_, ctypes.byref(op))
                flush(ogg.ogg_stream_pageout)
        if take <= 0:
            break
    flush(ogg.ogg_stream_flush)
    ogg.ogg_stream_clear(os_)
    vorbis.vorbis_block_clear(vb)
    vorbis.vorbis_dsp_clear(vd)
    vorbis.vorbis_comment_clear(vc)
    vorbis.vorbis_info_clear(vi)
    with open(out_path, 'wb') as f:
        f.write(out)
    return len(out)

# ---------------------------------------------------------------- WAV I/O

def read_wav(path):
    with wave.open(path, 'rb') as w:
        if w.getsampwidth() != 2:
            sys.exit('make_ogg: %s: only 16-bit PCM' % path)
        ch, rate, n = w.getnchannels(), w.getframerate(), w.getnframes()
        raw = w.readframes(n)
    n = len(raw) // (2 * ch)
    s = struct.unpack('<%dh' % (n * ch), raw[:n * ch * 2])
    return ch, rate, [list(s[c::ch]) for c in range(ch)]


def write_wav(path, rate, chans):
    n = len(chans[0])
    inter = [0] * (n * len(chans))
    for c, data in enumerate(chans):
        inter[c::len(chans)] = data
    with wave.open(path, 'wb') as w:
        w.setnchannels(len(chans))
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(struct.pack('<%dh' % len(inter), *inter))

# ---------------------------------------------------------------- the song

# "Faro": an original 8-bar tune in A minor (Am F C G), 100 bpm, written for
# KOs's tests. Melody as (beat, length in beats, MIDI note).
MELODY = [
    (0, 1, 69), (1, 0.5, 72), (1.5, 0.5, 71), (2, 1, 69), (3, 1, 64),
    (4, 1.5, 65), (5.5, 0.5, 67), (6, 1, 69), (7, 1, 72),
    (8, 1, 76), (9, 0.5, 74), (9.5, 0.5, 72), (10, 2, 72),
    (12, 1, 71), (13, 1, 72), (14, 1, 74), (15, 1, 71),
    (16, 1, 69), (17, 0.5, 72), (17.5, 0.5, 76), (18, 1, 81), (19, 1, 79),
    (20, 1.5, 77), (21.5, 0.5, 76), (22, 1, 74), (23, 1, 72),
    (24, 1, 72), (25, 1, 76), (26, 1, 79), (27, 1, 76),
    (28, 1, 74), (29, 1, 71), (30, 2, 69),
]
CHORDS = [(57, 60, 64), (53, 57, 60), (48, 52, 55), (55, 59, 62)]   # Am F C G, 4 beats each


def midi_hz(m):
    return 440.0 * 2 ** ((m - 69) / 12.0)


def song_pcm(rate, seconds):
    n = int(rate * seconds)
    left, right = [0.0] * n, [0.0] * n
    beat = 60.0 / 100
    bars = 32                                  # beats in the loop

    def add(start_s, dur_s, hz, amp, pan, decay, harm):
        a = int(start_s * rate)
        b = min(n, a + int((dur_s + decay * 2) * rate))
        w = 2 * math.pi * hz / rate
        gl, gr = amp * (1 - pan), amp * (1 + pan)
        for i in range(a, b):
            t = (i - a) / rate
            env = math.exp(-t / decay) * min(1.0, t * 200)
            if t > dur_s:
                env *= math.exp(-(t - dur_s) * 30)
            ph = w * (i - a)
            v = env * (math.sin(ph) + harm * math.sin(2 * ph) + harm * 0.4 * math.sin(3 * ph))
            left[i] += v * gl
            right[i] += v * gr

    loop = 0.0
    while loop < seconds:
        for b, l, m in MELODY:
            if loop + b * beat < seconds:
                add(loop + b * beat, l * beat, midi_hz(m), 0.20, 0.25, 0.35, 0.3)
        for k, ch in enumerate(CHORDS * 2):
            t0 = loop + k * 4 * beat
            if t0 >= seconds:
                break
            add(t0, 4 * beat, midi_hz(ch[0] - 12), 0.22, -0.1, 0.6, 0.15)          # bass
            for j, m in enumerate(ch):                                              # soft pad
                add(t0 + j * 0.02, 4 * beat, midi_hz(m), 0.05, -0.4 + 0.4 * j, 1.5, 0.0)
        # a soft click on every beat (deterministic noise)
        seed = 12345
        for k in range(bars):
            a = int((loop + k * beat) * rate)
            amp = 0.06 if k % 2 else 0.1
            for i in range(a, min(n, a + int(0.03 * rate))):
                seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
                v = ((seed >> 8) / 4194304.0 - 1.0) * amp * math.exp(-(i - a) / (0.006 * rate))
                left[i] += v
                right[i] += v
        loop += bars * beat
    # fade out over the last second, peak to -3 dBFS
    fade = int(rate)
    for i in range(max(0, n - fade), n):
        g = (n - i) / fade
        left[i] *= g
        right[i] *= g
    peak = max(max(abs(v) for v in left), max(abs(v) for v in right)) or 1.0
    k = 0.707 * 32767 / peak
    return [[int(round(v * k)) for v in left], [int(round(v * k)) for v in right]]

# ---------------------------------------------------------------- broken files

def ogg_pages(data):
    """[(offset, length)] of the pages, by their headers."""
    out, off = [], 0
    while off + 27 <= len(data) and data[off:off + 4] == b'OggS':
        nseg = data[off + 26]
        body = sum(data[off + 27:off + 27 + nseg])
        length = 27 + nseg + body
        out.append((off, length))
        off += length
    return out


def ogg_crc(page):
    """The Ogg page CRC (polynomial 0x04C11DB7, not reflected), CRC field as zero."""
    crc = 0
    for i, b in enumerate(page):
        if 22 <= i < 26:
            b = 0
        crc ^= b << 24
        for _ in range(8):
            crc = ((crc << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if crc & 0x80000000 else (crc << 1) & 0xFFFFFFFF
    return crc


def fix_crc(buf, off, length):
    buf[off + 22:off + 26] = struct.pack('<I', ogg_crc(bytes(buf[off:off + length])))


def broken(args):
    src = open(args.src, 'rb').read()
    pages = ogg_pages(src)
    if len(pages) < 6:
        sys.exit('make_ogg: %s: too few pages' % args.src)
    os.makedirs(args.dir, exist_ok=True)
    mid_off, mid_len = pages[len(pages) // 2]
    files = {}
    files['TRUNC.OGG'] = src[:mid_off + mid_len // 2]              # cut inside a page
    files['NOEOS.OGG'] = src[:pages[-1][0]]                         # cut between pages, no last page
    b = bytearray(src)
    b[mid_off + mid_len - 10] ^= 0x55                               # audio data, CRC no longer matches
    files['BADCRC.OGG'] = bytes(b)
    b = bytearray(src)
    b[pages[1][0] + pages[1][1] - 40] ^= 0x55                       # inside the setup header
    files['BADHDR.OGG'] = bytes(b)
    b = bytearray(src)
    b[mid_off + 18:mid_off + 22] = struct.pack('<I', 9999)          # page sequence number jumps
    fix_crc(b, mid_off, mid_len)                                    # (with a good CRC)
    files['BADSEQ.OGG'] = bytes(b)
    files['NOTOGG.OGG'] = b'This is not an Ogg file.\n' * 40
    files['EMPTY.OGG'] = b''
    for name, data in files.items():
        with open(os.path.join(args.dir, name), 'wb') as f:
            f.write(data)
    # Valid Vorbis in formats playogg does not play
    tone = [[int(8000 * math.sin(2 * math.pi * 440 * i / 22050)) for i in range(22050)]]
    encode(1, 22050, tone, os.path.join(args.dir, 'RATE22K.OGG'))
    tone3 = [[int(6000 * math.sin(2 * math.pi * (440 + 110 * c) * i / 48000)) for i in range(48000)] for c in range(3)]
    encode(3, 48000, tone3, os.path.join(args.dir, 'CH3.OGG'))
    print('broken files in %s: %s' % (args.dir, ', '.join(sorted(list(files) + ['RATE22K.OGG', 'CH3.OGG']))))
    return 0

# ---------------------------------------------------------------- commands

def song(args):
    pcm = song_pcm(args.rate, args.seconds)
    if args.wav:
        write_wav(args.wav, args.rate, pcm)
    size = encode(2, args.rate, pcm, args.out, args.quality,
                  tags=[('TITLE', 'Faro'), ('ARTIST', 'KOs test tune'), ('LICENSE', 'same as KOs')])
    print('%s: %d Hz stereo, %.1f s, %d bytes (WAV would be %d)' % (
        args.out, args.rate, args.seconds, size, len(pcm[0]) * 4 + 44))
    return 0


def encode_cmd(args):
    ch, rate, chans = read_wav(args.wav)
    tags = [(k, v) for k, v in (('TITLE', args.title), ('ARTIST', args.artist)) if v]
    size = encode(ch, rate, chans, args.out, args.quality, tags)
    print('%s: %d Hz, %d channel(s), %d frames, %d bytes' % (args.out, rate, ch, len(chans[0]), size))
    return 0


def compare(args):
    rch, rrate, ref = read_wav(args.ref)
    dch, drate, dec = read_wav(args.decoded)
    if rrate != drate or rch != dch:
        print('FAIL: %s is %d Hz x%d, %s is %d Hz x%d' % (args.ref, rrate, rch, args.decoded, drate, dch))
        return 1
    r0, d0 = ref[0], dec[0]
    # Align: the first loud sample of each, then refine by correlation
    def first_loud(x):
        for i, v in enumerate(x):
            if abs(v) > 2000:
                return i
        return 0
    guess = first_loud(d0) - first_loud(r0)
    best, best_lag = None, guess
    win = min(len(r0), rrate * 2)
    for lag in range(guess - 64, guess + 65):
        if lag < 0 or lag + win > len(d0):
            continue
        s = sum(r0[i] * d0[i + lag] for i in range(0, win, 3))
        if best is None or s > best:
            best, best_lag = s, lag
    lag = best_lag
    n = min(len(r0), len(d0) - lag)
    if n <= 0:
        print('FAIL: the decoded sound is shorter than the offset %d' % lag)
        return 1
    sig = noise = 0
    for c in range(rch):
        r, d = ref[c], dec[c]
        for i in range(n):
            e = d[i + lag] - r[i]
            sig += r[i] * r[i]
            noise += e * e
    snr = 10 * math.log10(sig / noise) if noise else 99.0
    print('compare: offset %d frames, %d frames compared of %d (%.1f%%), SNR %.1f dB' % (
        lag, n, len(r0), 100.0 * n / len(r0), snr))
    ok = True
    if snr < args.min_snr:
        print('FAIL: SNR %.1f dB < %.1f dB' % (snr, args.min_snr))
        ok = False
    if n < len(r0) - args.max_missing:
        print('FAIL: %d frames missing at the end' % (len(r0) - n))
        ok = False
    return 0 if ok else 1


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = p.add_subparsers(dest='mode', required=True)
    s = sub.add_parser('song')
    s.add_argument('out')
    s.add_argument('--wav')
    s.add_argument('--rate', type=int, default=48000)
    s.add_argument('--seconds', type=float, default=24.0)
    s.add_argument('--quality', type=float, default=0.4)
    e = sub.add_parser('encode')
    e.add_argument('wav')
    e.add_argument('out')
    e.add_argument('--quality', type=float, default=0.4)
    e.add_argument('--title')
    e.add_argument('--artist')
    b = sub.add_parser('broken')
    b.add_argument('dir')
    b.add_argument('src')
    c = sub.add_parser('compare')
    c.add_argument('ref')
    c.add_argument('decoded')
    c.add_argument('--min-snr', type=float, default=15.0)
    c.add_argument('--max-missing', type=int, default=2048,
                   help='frames the decoded sound may lack at the end (QEMU drops ~1188)')
    a = p.parse_args()
    return {'song': song, 'encode': encode_cmd, 'broken': broken, 'compare': compare}[a.mode](a)


if __name__ == '__main__':
    sys.exit(main())
