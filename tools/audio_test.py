#!/usr/bin/env python3
"""Automatic audio check for KOs in QEMU (#33).

  audio_test.py run   [--iso PATH] [--hz 440] [--ms 1000] [--stall 0] [--out DIR]
  audio_test.py check WAV [--hz 440] [--ms 1000] [--stall 0]
  audio_test.py tones WAV --hz 440 --hz 660 [--together-ms 500]

`run` boots the ISO headless with an Intel HDA controller whose output goes
to a WAV file (QEMU's `wav` audio backend: no host sound device needed). It
asks KOs for a tone through fw_cfg (opt/kos/audiotest=<hz>:<ms>[:<stall>]),
waits for "audiotest: done" in the serial log, stops QEMU and checks the
WAV. `check` only checks a WAV captured before.

The WAV passes when:
  - it is not silent (peak above --min-peak);
  - the measured frequency is within --freq-tol (fraction) of --hz;
  - the non-silent duration is within --dur-tol (fraction) of --ms;
  - with --stall, there is a silent gap inside the sound (the underrun).
`run` also needs "audiotest: done ok" from KOs.

`tones` checks a WAV with several programs playing at once (#35, the mixer):
each --hz must be heard for at least --min-ms, and all of them together for
at least --together-ms. It measures each frequency in 1024-frame windows
(Hann window, Goertzel); a tone counts as heard in a window when its
amplitude there is above --min-amp.

Exit status 0 on success, 1 on a failed check, 2 on a usage or QEMU error.
Only the Python standard library is used.
"""

import argparse
import math
import os
import signal
import struct
import subprocess
import sys
import time
import wave

GAP_FRAMES = 64           # a run of zero samples this long counts as silence


def analyse(path):
    """Return (rate, frames, left channel samples)."""
    with wave.open(path, 'rb') as w:
        if w.getsampwidth() != 2:
            raise ValueError('%s: %d-byte samples, expected 16-bit' % (path, w.getsampwidth()))
        rate, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
        raw = w.readframes(n)
    n = len(raw) // (2 * ch)              # trust the data, not a header QEMU may not have finished
    samples = struct.unpack('<%dh' % (n * ch), raw[:n * ch * 2])
    return rate, n, samples[0::ch]


def segments(left):
    """Non-silent segments [(start, end)], split at zero runs >= GAP_FRAMES."""
    segs, start, zeros = [], None, 0
    for i, v in enumerate(left):
        if v == 0:
            zeros += 1
            if start is not None and zeros >= GAP_FRAMES:
                segs.append((start, i - zeros + 1))
                start = None
        else:
            if start is None:
                start = i
            zeros = 0
    if start is not None:
        segs.append((start, len(left) - zeros))
    return segs


def frequency(left, rate, segs):
    """Average frequency from rising zero crossings inside the segments."""
    cycles, span = 0, 0
    for a, b in segs:
        cross = [k for k in range(a + 1, b) if left[k - 1] < 0 <= left[k]]
        if len(cross) > 1:
            cycles += len(cross) - 1
            span += cross[-1] - cross[0]
    return cycles * rate / span if span else 0.0


def check_wav(path, hz, ms, stall, min_peak, freq_tol, dur_tol):
    rate, n, left = analyse(path)
    segs = segments(left)
    sound = sum(b - a for a, b in segs)
    peak = max((abs(v) for v in left), default=0)
    freq = frequency(left, rate, segs)
    dur_ms = sound * 1000.0 / rate if rate else 0.0
    gaps = [(segs[i + 1][0] - segs[i][1]) * 1000.0 / rate for i in range(len(segs) - 1)]

    print('wav: %s, %d Hz, %d frames (%.0f ms)' % (path, rate, n, n * 1000.0 / rate if rate else 0))
    print('wav: peak %d, %.2f Hz, %.0f ms of sound in %d segment(s)%s' % (
        peak, freq, dur_ms, len(segs), (', gaps ' + ', '.join('%.0f ms' % g for g in gaps)) if gaps else ''))

    failures = []
    if peak < min_peak:
        failures.append('silent: peak %d < %d' % (peak, min_peak))
    else:
        if abs(freq - hz) > hz * freq_tol:
            failures.append('frequency %.2f Hz, expected %d Hz +-%.1f%%' % (freq, hz, freq_tol * 100))
        if abs(dur_ms - ms) > ms * dur_tol:
            failures.append('sound lasts %.0f ms, expected %d ms +-%.1f%%' % (dur_ms, ms, dur_tol * 100))
        if stall and not gaps:
            failures.append('a %d ms writer stall left no silent gap' % stall)
    for f in failures:
        print('FAIL: ' + f)
    return not failures


WINDOW = 1024


def tone_amplitudes(left, rate, hz):
    """Amplitude of `hz` in each WINDOW-frame window (Hann, Goertzel)."""
    coeff = 2.0 * math.cos(2.0 * math.pi * hz / rate)
    hann = [0.5 - 0.5 * math.cos(2.0 * math.pi * k / (WINDOW - 1)) for k in range(WINDOW)]
    out = []
    for start in range(0, len(left) - WINDOW + 1, WINDOW):
        s1 = s2 = 0.0
        for k in range(WINDOW):
            s0 = left[start + k] * hann[k] + coeff * s1 - s2
            s2, s1 = s1, s0
        power = s1 * s1 + s2 * s2 - coeff * s1 * s2
        out.append(2.0 * math.sqrt(max(power, 0.0)) / (WINDOW * 0.5))   # 0.5: the Hann window's gain
    return out


def check_tones(path, freqs, min_amp, min_ms, together_ms):
    rate, n, left = analyse(path)
    amps = [tone_amplitudes(left, rate, hz) for hz in freqs]
    win_ms = WINDOW * 1000.0 / rate
    heard = [[a > min_amp for a in amp] for amp in amps]
    together = sum(1 for w in zip(*heard) if all(w))
    print('wav: %s, %d Hz, %d frames (%.0f ms)' % (path, rate, n, n * 1000.0 / rate if rate else 0))
    failures = []
    for hz, h, amp in zip(freqs, heard, amps):
        ms = sum(h) * win_ms
        print('wav: %d Hz heard for %.0f ms, peak amplitude %.0f' % (hz, ms, max(amp, default=0)))
        if ms < min_ms:
            failures.append('%d Hz heard for %.0f ms, expected at least %d ms' % (hz, ms, min_ms))
    print('wav: all together for %.0f ms' % (together * win_ms))
    if together * win_ms < together_ms:
        failures.append('the tones were heard together for %.0f ms, expected at least %d ms' % (together * win_ms, together_ms))
    for f in failures:
        print('FAIL: ' + f)
    return not failures


def run(args):
    iso = args.iso or os.path.expanduser('~/.cache/kos-system/build/mykernel.iso')
    if not os.path.isfile(iso):
        print('no ISO at %s (build the "iso" target or pass --iso)' % iso)
        return 2
    os.makedirs(args.out, exist_ok=True)
    wav = os.path.join(args.out, 'audio.wav')
    serial = os.path.join(args.out, 'serial.log')
    for p in (wav, serial):
        if os.path.exists(p):
            os.remove(p)
    spec = '%d:%d' % (args.hz, args.ms) + (':%d' % args.stall if args.stall else '')   # QEMU splits on commas
    cmd = [args.qemu, '-boot', 'd', '-cdrom', iso, '-m', '512', '-smp', '2', '-accel', 'tcg',
           '-display', 'none', '-machine', 'usb=off', '-serial', 'file:' + serial, '-monitor', 'none',
           '-audiodev', 'wav,id=snd0,path=' + wav,
           '-device', 'intel-hda', '-device', 'hda-duplex,audiodev=snd0',
           '-fw_cfg', 'name=opt/kos/audiotest,string=' + spec]
    if args.disk:
        cmd[5:5] = ['-snapshot', '-drive', 'file=%s,format=raw,if=ide,index=0' % args.disk]
    print('qemu: ' + ' '.join(cmd))
    try:
        qemu = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    except OSError as e:
        print('cannot start %s: %s' % (args.qemu, e))
        return 2

    done = None
    deadline = time.time() + args.timeout
    while time.time() < deadline and qemu.poll() is None:
        time.sleep(1)
        try:
            with open(serial, 'rb') as f:
                log = f.read().decode('latin-1')
        except OSError:
            continue
        for line in log.splitlines():
            if 'audiotest: done' in line:
                done = line.strip()
        if done:
            break
    # SIGTERM lets QEMU close the WAV (it writes the final header sizes)
    if qemu.poll() is None:
        qemu.send_signal(signal.SIGTERM)
        try:
            qemu.wait(timeout=20)
        except subprocess.TimeoutExpired:
            qemu.kill()
            qemu.wait()
    err = qemu.stderr.read().decode('utf-8', 'replace').strip() if qemu.stderr else ''

    try:
        with open(serial, 'rb') as f:
            for line in f.read().decode('latin-1').splitlines():
                if 'audiotest:' in line or 'hdatone:' in line or line.lstrip().startswith(('ring ', 'drained', 'NOT drained')):
                    print('kos: ' + line.strip())
    except OSError:
        pass
    if not done:
        if qemu.returncode not in (None, 0, -signal.SIGTERM) and time.time() < deadline:
            print('FAIL: QEMU exited with status %s' % qemu.returncode)
        else:
            print('FAIL: no "audiotest: done" within %d s' % args.timeout)
        if err:
            print('qemu: ' + err)
        return 1
    if not os.path.isfile(wav):
        print('FAIL: QEMU wrote no WAV' + (': ' + err if err else ''))
        return 1
    ok = 'done ok' in done
    if not ok:
        print('FAIL: KOs reported: ' + done)
    ok = check_wav(wav, args.hz, args.ms, args.stall, args.min_peak, args.freq_tol, args.dur_tol) and ok
    print('audio test: %s' % ('PASS' if ok else 'FAIL'))
    return 0 if ok else 1


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sub = p.add_subparsers(dest='mode', required=True)
    t = sub.add_parser('tones')
    t.add_argument('wav')
    t.add_argument('--hz', type=int, action='append', required=True, help='a frequency that must be heard (repeat)')
    t.add_argument('--min-amp', type=float, default=1000.0)
    t.add_argument('--min-ms', type=int, default=300)
    t.add_argument('--together-ms', type=int, default=300)
    for name in ('run', 'check'):
        s = sub.add_parser(name)
        if name == 'check':
            s.add_argument('wav')
        else:
            s.add_argument('--iso', help='default ~/.cache/kos-system/build/mykernel.iso')
            s.add_argument('--disk', help='optional data disk (opened with -snapshot)')
            s.add_argument('--out', default='audio-test', help='directory for audio.wav and serial.log')
            s.add_argument('--qemu', default='qemu-system-i386')
            s.add_argument('--timeout', type=int, default=300, help='seconds to wait for KOs')
        s.add_argument('--hz', type=int, default=440)
        s.add_argument('--ms', type=int, default=1000)
        s.add_argument('--stall', type=int, default=0, help='writer stall in ms (forces an underrun)')
        s.add_argument('--min-peak', type=int, default=1000)
        s.add_argument('--freq-tol', type=float, default=0.01)
        s.add_argument('--dur-tol', type=float, default=0.05)
    args = p.parse_args()
    if args.mode == 'tones':
        try:
            ok = check_tones(args.wav, args.hz, args.min_amp, args.min_ms, args.together_ms)
        except (OSError, ValueError, wave.Error) as e:
            print('cannot read %s: %s' % (args.wav, e))
            return 2
        print('audio tones: %s' % ('PASS' if ok else 'FAIL'))
        return 0 if ok else 1
    if args.mode == 'check':
        try:
            ok = check_wav(args.wav, args.hz, args.ms, args.stall, args.min_peak, args.freq_tol, args.dur_tol)
        except (OSError, ValueError, wave.Error) as e:
            print('cannot read %s: %s' % (args.wav, e))
            return 2
        print('audio check: %s' % ('PASS' if ok else 'FAIL'))
        return 0 if ok else 1
    return run(args)


if __name__ == '__main__':
    sys.exit(main())
