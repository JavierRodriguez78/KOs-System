// audiodemo: checks the audio API (<kos/audio.h>) and plays a tone with it.
//
//   audiodemo              run the checks, then play 1.5 s of 440 Hz, drain,
//                          check that stop silences a second tone at once,
//                          and play 440 Hz while other programs play too
//   audiodemo play HZ MS [RATE]  only play a tone (to listen to it), at the
//                          device's rate or at RATE (44100 or 48000: the
//                          service converts the other one)
//   audiodemo volplay HZ MS  used by audiodemo itself: play a tone, turning
//                          it down, muting and unmuting it on the way
//   audiodemo child H      used by audiodemo itself: try to use stream H,
//                          which belongs to another process
//   audiodemo leak         used by audiodemo itself: open a stream, queue
//                          sound and exit without closing it
//
// Prints one PASS/FAIL line per check and a summary; the exit code is the
// number of failures. Without a sound card the checks are that there is no
// device and that opening one fails with KOS_AUDIO_E_UNAVAILABLE. It needs
// no desktop: it runs the same from the text-mode shell.

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>
#include <lib/libc/net.h>
#include <kos/audio.h>

static int g_fail = 0, g_pass = 0;
static const char* g_failed[8];             // repeated in the summary (the screen scrolls)

static void failed(const char* what) {
    if (g_fail < 8) g_failed[g_fail] = what;
    ++g_fail;
}

static void check(const char* what, int32_t got, int32_t want) {
    if (got == want) { ++g_pass; kos_printf("PASS %s\n", what); }
    else { failed(what); kos_printf("FAIL %s: got %d, want %d\n", what, got, want); }
}

static void check_true(const char* what, int ok) {
    if (ok) { ++g_pass; kos_printf("PASS %s\n", what); }
    else { failed(what); kos_printf("FAIL %s\n", what); }
}

static int summary(const char* note) {
    int i;
    kos_printf("audiodemo: %d passed, %d failed%s\n", g_pass, g_fail, note);
    for (i = 0; i < g_fail && i < 8; ++i) kos_printf("  failed: %s\n", g_failed[i]);
    return g_fail;
}

static kos_audio_stream_desc_t desc(uint32_t buffer, uint32_t start) {
    kos_audio_stream_desc_t d;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_AUDIO_ABI_VERSION;
    d.buffer_frames = buffer;
    d.start_frames = start;
    {
        const char* n = "audiodemo";
        uint32_t i = 0;
        for (; n[i]; ++i) d.name[i] = n[i];
    }
    return d;
}

static kos_audio_status_t status(kos_audio_stream_t s, int32_t* rc) {
    kos_audio_status_t st;
    memset(&st, 0, sizeof st);
    st.struct_size = sizeof st;
    int32_t r = kos_audio_status(s, &st);
    if (rc) *rc = r;
    return st;
}

// A sine from a quarter-wave table, 32-bit phase accumulator
static const int16_t kQuarter[65] = {
    0, 196, 392, 588, 784, 979, 1174, 1368, 1561, 1753, 1943, 2133, 2321, 2508, 2693, 2876,
    3058, 3237, 3415, 3591, 3764, 3935, 4104, 4270, 4433, 4594, 4752, 4907, 5060, 5209, 5355, 5498,
    5637, 5774, 5906, 6036, 6161, 6283, 6402, 6516, 6627, 6733, 6836, 6935, 7029, 7120, 7206, 7288,
    7366, 7440, 7509, 7574, 7635, 7691, 7742, 7789, 7831, 7869, 7902, 7931, 7955, 7974, 7988, 7997, 8000,
};

static int16_t sine(uint32_t phase) {
    uint32_t i = (phase >> 24) & 0xFF;          // 256 steps per cycle
    uint32_t q = i & 63;
    switch (i >> 6) {
        case 0:  return kQuarter[q];
        case 1:  return kQuarter[64 - q];
        case 2:  return (int16_t)-kQuarter[q];
        default: return (int16_t)-kQuarter[64 - q];
    }
}

// Fill `frames` stereo frames of a tone; returns the new phase
static uint32_t tone(int16_t* buf, uint32_t frames, uint32_t phase, uint32_t step) {
    for (uint32_t i = 0; i < frames; ++i) {
        int16_t v = sine(phase);
        buf[2 * i] = v;
        buf[2 * i + 1] = v;
        phase += step;
    }
    return phase;
}

static uint32_t phase_step(uint32_t hz, uint32_t rate) {
    // 2^32 * hz / rate without 64-bit division in the program
    uint32_t q = 0, rem = hz, i;
    for (i = 0; i < 32; ++i) {             // long division, one bit at a time
        rem <<= 1;
        q <<= 1;
        if (rem >= rate) { rem -= rate; q |= 1; }
    }
    return q;
}

static int16_t g_buf[2 * 1024];

// Play hz for ms with blocking writes; returns frames queued
static uint32_t play(kos_audio_stream_t s, uint32_t rate, uint32_t hz, uint32_t ms) {
    uint32_t total = rate / 1000 * ms, done = 0, phase = 0, step = phase_step(hz, rate);
    while (done < total) {
        uint32_t n = total - done > 1024 ? 1024 : total - done;
        phase = tone(g_buf, n, phase, step);
        int32_t w = kos_audio_write(s, g_buf, n, KOS_AUDIO_FOREVER);
        if (w < 0) { kos_printf("write failed: %d\n", w); break; }
        done += (uint32_t)w;
        if ((uint32_t)w < n) break;
    }
    return done;
}

static uint32_t parse_u(const char* s) {
    uint32_t v = 0;
    while (s && *s >= '0' && *s <= '9') v = v * 10 + (uint32_t)(*s++ - '0');
    return v;
}

static uint32_t parse_hex(const char* s) {
    uint32_t v = 0;
    for (; s && *s; ++s) {
        char c = *s;
        if (c >= '0' && c <= '9') v = v * 16 + (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = v * 16 + (uint32_t)(c - 'a' + 10);
        else break;
    }
    return v;
}

static int child(const char* hex) {
    kos_audio_stream_t h = parse_hex(hex);
    int32_t rc;
    check("child: write to another process's stream refused", kos_audio_write(h, g_buf, 1, 0), KOS_AUDIO_E_HANDLE);
    status(h, &rc);
    check("child: status of another process's stream refused", rc, KOS_AUDIO_E_HANDLE);
    check("child: stop of another process's stream refused", kos_audio_stop(h), KOS_AUDIO_E_HANDLE);
    check("child: volume of another process's stream refused", kos_audio_set_volume(h, 0, 1), KOS_AUDIO_E_HANDLE);
    check("child: close of another process's stream refused", kos_audio_close(h), KOS_AUDIO_E_HANDLE);
    return g_fail;
}

static int leak(void) {
    kos_audio_stream_desc_t d = desc(0, 0);
    kos_audio_stream_t s = 0;
    if (kos_audio_open(&d, &s) != KOS_AUDIO_OK) return 1;
    kos_audio_stream_info_t si;
    memset(&si, 0, sizeof si);
    si.struct_size = sizeof si;
    kos_audio_stream_info(s, &si);
    uint32_t n = si.buffer_frames < 1024 ? si.buffer_frames : 1024;
    tone(g_buf, n, 0, phase_step(880, si.format.rate));
    kos_audio_write(s, g_buf, n, 0);
    return 0;                                   // exit with the stream open
}

static int play_only(uint32_t hz, uint32_t ms, uint32_t rate) {
    kos_audio_stream_desc_t d = desc(0, 0);
    kos_audio_stream_t s = 0;
    d.format.rate = rate;
    int32_t r = kos_audio_open(&d, &s);
    if (r != KOS_AUDIO_OK) { kos_printf("audiodemo: cannot open the audio output (%d)\n", r); return 1; }
    kos_audio_stream_info_t si;
    memset(&si, 0, sizeof si);
    si.struct_size = sizeof si;
    kos_audio_stream_info(s, &si);
    uint32_t done = play(s, si.format.rate, hz, ms);
    r = kos_audio_drain(s, KOS_AUDIO_FOREVER);
    int32_t rc;
    kos_audio_status_t st = status(s, &rc);
    kos_printf("audiodemo: %u Hz at %u Hz, %u frames queued, %u played, %u underruns, drain %d\n",
               hz, si.format.rate, done, st.played_lo, st.underruns, r);
    kos_audio_close(s);
    return r == KOS_AUDIO_OK && st.played_lo == done ? 0 : 1;
}

// A tone whose volume changes on the way: full, half, muted, full again.
// Its exit code is the number of failed checks.
static int volplay(uint32_t hz, uint32_t ms) {
    kos_audio_stream_desc_t d = desc(0, 0);
    kos_audio_stream_t s = 0;
    uint32_t v = 0, m = 0, part, rate;
    if (kos_audio_open(&d, &s) != KOS_AUDIO_OK) return 1;
    kos_audio_stream_info_t si;
    memset(&si, 0, sizeof si);
    si.struct_size = sizeof si;
    kos_audio_stream_info(s, &si);
    rate = si.format.rate;
    part = ms / 4;
    play(s, rate, hz, part);
    check("volplay: half volume", kos_audio_set_volume(s, KOS_AUDIO_VOLUME_UNITY / 2, 0), KOS_AUDIO_OK);
    play(s, rate, hz, part);
    check("volplay: mute", kos_audio_set_volume(s, KOS_AUDIO_VOLUME_UNITY / 2, 1), KOS_AUDIO_OK);
    check("volplay: get_volume", kos_audio_get_volume(s, &v, &m), KOS_AUDIO_OK);
    check_true("volplay: half and muted", v == KOS_AUDIO_VOLUME_UNITY / 2 && m == 1);
    play(s, rate, hz, part);
    check("volplay: full volume, unmuted", kos_audio_set_volume(s, KOS_AUDIO_VOLUME_UNITY, 0), KOS_AUDIO_OK);
    play(s, rate, hz, part);
    check("volplay: drain", kos_audio_drain(s, KOS_AUDIO_FOREVER), KOS_AUDIO_OK);
    kos_audio_close(s);
    return g_fail;
}

// Queue 2 s of 440 Hz in one stream and run `cmd` (another program) while it
// plays: the two are mixed, and nothing the other one does may cut ours
static void play_alongside(const char* what, const char* cmd) {
    kos_audio_stream_desc_t d = desc(KOS_AUDIO_BUFFER_MAX, 0);
    kos_audio_stream_t s = 0;
    int32_t rc, code = -1;
    uint32_t queued = 0, total, phase = 0, step, t0;
    char line[96];
    kos_audio_status_t st;
    snprintf(line, sizeof line, "%s: open", what);
    check(line, kos_audio_open(&d, &s), KOS_AUDIO_OK);
    kos_audio_stream_info_t si;
    memset(&si, 0, sizeof si);
    si.struct_size = sizeof si;
    kos_audio_stream_info(s, &si);
    total = si.buffer_frames;                   // 2 s at 48 kHz
    step = phase_step(440, si.format.rate);
    while (queued < total) {
        uint32_t n = total - queued > 1024 ? 1024 : total - queued;
        phase = tone(g_buf, n, phase, step);
        queued += (uint32_t)kos_audio_write(s, g_buf, n, 0);
    }
    t0 = kos_uptime_ms();
    snprintf(line, sizeof line, "%s: the other program ran", what);
    check(line, kos_run((const int8_t*)cmd, 0, 0, &code), 0);
    snprintf(line, sizeof line, "%s: the other program passed", what);
    check(line, code, 0);
    st = status(s, &rc);
    kos_printf("%s: other program took %u ms; ours played %u of %u, %u underruns\n",
               what, kos_uptime_ms() - t0, st.played_lo, queued, st.underruns);
    snprintf(line, sizeof line, "%s: ours kept playing meanwhile", what);
    check_true(line, st.played_lo > 0 && st.state == KOS_AUDIO_STATE_PLAYING);
    snprintf(line, sizeof line, "%s: drain", what);
    check(line, kos_audio_drain(s, KOS_AUDIO_FOREVER), KOS_AUDIO_OK);
    st = status(s, &rc);
    snprintf(line, sizeof line, "%s: every frame of ours played", what);
    check(line, (int32_t)st.played_lo, (int32_t)queued);
    snprintf(line, sizeof line, "%s: no underrun in ours", what);
    check(line, (int32_t)st.underruns, 0);
    kos_audio_close(s);
}

int main(void) {
    int32_t argc = kos_argc();
    const char* a1 = argc > 1 ? (const char*)kos_argv(1) : "";
    if (strcmp(a1, "child") == 0) return child(argc > 2 ? (const char*)kos_argv(2) : "0");
    if (strcmp(a1, "leak") == 0) return leak();
    if (strcmp(a1, "volplay") == 0)
        return volplay(argc > 2 ? parse_u((const char*)kos_argv(2)) : 660, argc > 3 ? parse_u((const char*)kos_argv(3)) : 1000);
    if (strcmp(a1, "play") == 0)
        return play_only(argc > 2 ? parse_u((const char*)kos_argv(2)) : 440, argc > 3 ? parse_u((const char*)kos_argv(3)) : 1000,
                         argc > 4 ? parse_u((const char*)kos_argv(4)) : 0);

    kos_audio_stream_desc_t d;
    kos_audio_stream_t s = 0, x = 0;
    int32_t rc;
    int32_t count = kos_audio_device_count();
    kos_printf("audiodemo: %d audio device(s)\n", count);

    if (count == 0) {
        d = desc(0, 0);
        check("no device: open refused", kos_audio_open(&d, &x), KOS_AUDIO_E_UNAVAILABLE);
        kos_audio_device_info_t di;
        memset(&di, 0, sizeof di);
        di.struct_size = sizeof di;
        check("no device: device_info refused", kos_audio_device_info(0, &di), KOS_AUDIO_E_UNAVAILABLE);
        return summary(" (no sound card)");
    }

    // Device
    kos_audio_device_info_t di;
    memset(&di, 0, sizeof di);
    di.struct_size = 4;
    check("device_info with a short struct_size refused", kos_audio_device_info(0, &di), KOS_AUDIO_E_INVALID);
    di.struct_size = sizeof di;
    check("device_info of a device that does not exist", kos_audio_device_info(1, &di), KOS_AUDIO_E_UNAVAILABLE);
    check("device_info", kos_audio_device_info(0, &di), KOS_AUDIO_OK);
    kos_printf("device %u \"%s\": rate %u, channels %u, flags 0x%x\n", di.id, di.name, di.preferred.rate, di.channels_max, di.flags);
    check_true("device is the default output", (di.flags & (KOS_AUDIO_DEV_OUTPUT | KOS_AUDIO_DEV_DEFAULT)) == (KOS_AUDIO_DEV_OUTPUT | KOS_AUDIO_DEV_DEFAULT));
    check_true("device takes 44100 and 48000 Hz", (di.rates & (KOS_AUDIO_RATE_44100 | KOS_AUDIO_RATE_48000)) == (KOS_AUDIO_RATE_44100 | KOS_AUDIO_RATE_48000));

    // Opening: validation and negotiation
    d = desc(0, 0); d.struct_size = 8;
    check("short struct_size refused", kos_audio_open(&d, &x), KOS_AUDIO_E_INVALID);
    d = desc(0, 0); d.reserved[0] = 1;
    check("reserved field set refused", kos_audio_open(&d, &x), KOS_AUDIO_E_INVALID);
    check("null desc refused", kos_audio_open(0, &x), KOS_AUDIO_E_INVALID);
    d = desc(0, 0); d.abi_version = KOS_AUDIO_ABI_VERSION + 1;
    check("newer ABI version refused", kos_audio_open(&d, &x), KOS_AUDIO_E_UNSUPPORTED);
    d = desc(0, 0); d.flags = 1;
    check("unknown flag refused", kos_audio_open(&d, &x), KOS_AUDIO_E_UNSUPPORTED);
    d = desc(0, 0); d.device = 7;
    check("unknown device refused", kos_audio_open(&d, &x), KOS_AUDIO_E_UNAVAILABLE);
    d = desc(0, 0); d.format.sample_format = 9;
    check("unknown sample format refused", kos_audio_open(&d, &x), KOS_AUDIO_E_UNSUPPORTED);
    d = desc(0, 0); d.format.channels = 6;
    check("6 channels refused", kos_audio_open(&d, &x), KOS_AUDIO_E_UNSUPPORTED);
    d = desc(0, 0); d.format.rate = 22050;
    check("22050 Hz refused (no silent fallback)", kos_audio_open(&d, &x), KOS_AUDIO_E_UNSUPPORTED);
    d = desc(0, 0); d.format.rate = 32000;
    check("32000 Hz refused", kos_audio_open(&d, &x), KOS_AUDIO_E_UNSUPPORTED);
    {
        // The other common rate is converted (#36): it keeps its own rate
        kos_audio_stream_info_t ri;
        uint32_t other = di.preferred.rate == 48000 ? 44100 : 48000;
        memset(&ri, 0, sizeof ri);
        ri.struct_size = sizeof ri;
        d = desc(0, 0); d.format.rate = other;
        check("the other rate accepted (converted)", kos_audio_open(&d, &x), KOS_AUDIO_OK);
        check("its stream_info", kos_audio_stream_info(x, &ri), KOS_AUDIO_OK);
        check("it keeps its own rate", (int32_t)ri.format.rate, (int32_t)other);
        check("close it", kos_audio_close(x), KOS_AUDIO_OK);
        x = 0;
    }

    // A small stream that starts only when full: partial and non-blocking writes
    d = desc(4800, 4800);
    check("open 4800-frame stream", kos_audio_open(&d, &s), KOS_AUDIO_OK);
    kos_audio_stream_info_t si;
    memset(&si, 0, sizeof si);
    si.struct_size = sizeof si;
    check("stream_info", kos_audio_stream_info(s, &si), KOS_AUDIO_OK);
    kos_printf("stream: %u Hz, %u ch, buffer %u, period %u, start %u\n",
               si.format.rate, si.format.channels, si.buffer_frames, si.period_frames, si.start_frames);
    // Several streams at once (mixed); at most KOS_AUDIO_MAX_STREAMS per process
    {
        kos_audio_stream_t more[KOS_AUDIO_MAX_STREAMS];
        uint32_t i, v = 0, m = 1;
        d = desc(0, 0);
        for (i = 0; i + 1 < KOS_AUDIO_MAX_STREAMS; ++i)
            check("another stream opens while one is open", kos_audio_open(&d, &more[i]), KOS_AUDIO_OK);
        check("one stream too many for a process refused", kos_audio_open(&d, &x), KOS_AUDIO_E_LIMIT);
        x = more[0];
        check("get_volume of a new stream", kos_audio_get_volume(x, &v, &m), KOS_AUDIO_OK);
        check_true("a stream opens at unity, not muted", v == KOS_AUDIO_VOLUME_UNITY && m == 0);
        check("volume over unity refused", kos_audio_set_volume(x, KOS_AUDIO_VOLUME_UNITY + 1, 0), KOS_AUDIO_E_INVALID);
        check("mute other than 0 or 1 refused", kos_audio_set_volume(x, 0, 2), KOS_AUDIO_E_INVALID);
        check("set_volume", kos_audio_set_volume(x, KOS_AUDIO_VOLUME_UNITY / 4, 1), KOS_AUDIO_OK);
        check("get_volume with null pointers", kos_audio_get_volume(x, 0, 0), KOS_AUDIO_OK);
        kos_audio_get_volume(x, &v, &m);
        check_true("volume and mute read back", v == KOS_AUDIO_VOLUME_UNITY / 4 && m == 1);
        check("master volume of a device that does not exist", kos_audio_get_master_volume(7, &v, &m), KOS_AUDIO_E_UNAVAILABLE);
        check("get_master_volume", kos_audio_get_master_volume(KOS_AUDIO_DEFAULT_DEVICE, &v, &m), KOS_AUDIO_OK);
        check("master volume over unity refused", kos_audio_set_master_volume(0, KOS_AUDIO_VOLUME_UNITY + 1, 0), KOS_AUDIO_E_INVALID);
        check("set_master_volume (unity, not muted)", kos_audio_set_master_volume(di.id, KOS_AUDIO_VOLUME_UNITY, 0), KOS_AUDIO_OK);
        for (i = 0; i + 1 < KOS_AUDIO_MAX_STREAMS; ++i) kos_audio_close(more[i]);
    }
    check("write: null data refused", kos_audio_write(s, 0, 10, 0), KOS_AUDIO_E_INVALID);
    check("write: frame count over 0x7FFFFFFF refused", kos_audio_write(s, g_buf, 0x80000000u, 0), KOS_AUDIO_E_INVALID);
    check("write of 0 frames", kos_audio_write(s, g_buf, 0, 0), 0);
    check("wait: min_free 0 refused", kos_audio_wait(s, 0, 0), KOS_AUDIO_E_INVALID);
    check("wait: min_free over the buffer refused", kos_audio_wait(s, 4801, 0), KOS_AUDIO_E_INVALID);
    {
        uint32_t i, t0;
        int32_t w = 0, got = 0;
        uint32_t phase = 0, step = phase_step(660, si.format.rate);
        // 3000 frames: under start_frames, stays STOPPED
        for (i = 0; i < 3; ++i) { phase = tone(g_buf, 1000, phase, step); got += kos_audio_write(s, g_buf, 1000, 0); }
        check("3000 frames queued", got, 3000);
        check("short of start_frames: still stopped", (int32_t)status(s, &rc).state, KOS_AUDIO_STATE_STOPPED);
        t0 = kos_uptime_ms();
        check("wait on a stopped stream ends at the timeout with 0", kos_audio_wait(s, 2000, 100), 0);
        check_true("... after about 100 ms", kos_uptime_ms() - t0 >= 90);
        // Non-blocking write of 1000 into 1800 free: all, still short of start_frames
        phase = tone(g_buf, 1000, phase, step);
        w = kos_audio_write(s, g_buf, 1000, 0);
        check("non-blocking write that fits", w, 1000);
        check("4000 of 4800 start frames: still stopped", (int32_t)status(s, &rc).state, KOS_AUDIO_STATE_STOPPED);
        // ... then of 1000 into 800 free: partial, and the queue reaches start_frames
        phase = tone(g_buf, 1000, phase, step);
        t0 = kos_uptime_ms();
        w = kos_audio_write(s, g_buf, 1000, 0);
        check("non-blocking write into 800 free frames takes 800", w, 800);
        check_true("... and does not wait", kos_uptime_ms() - t0 < 20);
        check("start_frames reached: playing", (int32_t)status(s, &rc).state, KOS_AUDIO_STATE_PLAYING);
    }
    check("stop", kos_audio_stop(s), KOS_AUDIO_OK);
    {
        kos_audio_status_t st = status(s, &rc);
        check("after stop: stopped", (int32_t)st.state, KOS_AUDIO_STATE_STOPPED);
        check("after stop: queue empty", (int32_t)st.queued_frames, 0);
    }

    // Another process may not use our stream
    {
        char cmd[48];
        int32_t code = -1;
        snprintf(cmd, sizeof cmd, "audiodemo child %x", s);
        check("child process ran", kos_run((const int8_t*)cmd, 0, 0, &code), 0);
        check("child process saw its access refused", code, 0);
    }
    check("close", kos_audio_close(s), KOS_AUDIO_OK);
    check("close again (stale handle) refused", kos_audio_close(s), KOS_AUDIO_E_HANDLE);
    check("write to a closed stream refused", kos_audio_write(s, g_buf, 1, 0), KOS_AUDIO_E_HANDLE);

    // A process that exits with its stream open: the service closes it
    {
        int32_t code = -1;
        check("leaking child ran", kos_run((const int8_t*)"audiodemo leak", 0, 0, &code), 0);
        check("leaking child opened a stream", code, 0);
        d = desc(0, 0);
        check("the stream it left open was closed: open works", kos_audio_open(&d, &s), KOS_AUDIO_OK);
    }

    // Play 1.5 s, drain, every frame played
    {
        uint32_t queued, t0 = kos_uptime_ms(), ms;
        kos_audio_status_t st;
        memset(&si, 0, sizeof si);
        si.struct_size = sizeof si;
        kos_audio_stream_info(s, &si);
        queued = play(s, si.format.rate, 440, 1500);
        check("1.5 s of 440 Hz queued", (int32_t)queued, (int32_t)(si.format.rate / 1000 * 1500));
        check("drain", kos_audio_drain(s, KOS_AUDIO_FOREVER), KOS_AUDIO_OK);
        ms = kos_uptime_ms() - t0;
        st = status(s, &rc);
        kos_printf("played %u frames in %u ms, %u underruns\n", st.played_lo, ms, st.underruns);
        check("drained: stopped", (int32_t)st.state, KOS_AUDIO_STATE_STOPPED);
        check("every frame written was played", (int32_t)st.played_lo, (int32_t)queued);
        check_true("it took about 1.5 s", ms >= 1400 && ms < 2500);
        check("drain of an empty stream returns at once", kos_audio_drain(s, 0), KOS_AUDIO_OK);
    }

    check("close", kos_audio_close(s), KOS_AUDIO_OK);

    // Stop silences at once: 1 s queued, stop after ~300 ms, nothing more is played
    d = desc(si.format.rate, 0);
    check("open a 1 s stream", kos_audio_open(&d, &s), KOS_AUDIO_OK);
    {
        uint32_t step = phase_step(880, si.format.rate), phase = 0, queued = 0, total = si.format.rate;
        uint32_t played_at_stop;
        while (queued < total) {
            uint32_t n = total - queued > 1024 ? 1024 : total - queued;
            phase = tone(g_buf, n, phase, step);
            queued += (uint32_t)kos_audio_write(s, g_buf, n, 0);
        }
        kos_sleep_ms(300);
        check_true("tone is playing", status(s, &rc).played_lo > 0);
        check("stop while playing", kos_audio_stop(s), KOS_AUDIO_OK);
        played_at_stop = status(s, &rc).played_lo;
        check_true("stopped well before the end", played_at_stop < total - total / 4);
        kos_sleep_ms(300);
        check("nothing played after stop", (int32_t)status(s, &rc).played_lo, (int32_t)played_at_stop);
        check("drain after stop: nothing to drain", kos_audio_drain(s, 0), KOS_AUDIO_OK);
        kos_printf("stopped after %u of %u frames\n", played_at_stop, total);
    }
    check("close", kos_audio_close(s), KOS_AUDIO_OK);

    // Mixing (#35): another program plays while we do
    play_alongside("with a 660 Hz program", "audiodemo play 660 1000");
    play_alongside("with a program changing its volume", "audiodemo volplay 660 1000");
    play_alongside("with a program exiting with its stream open", "audiodemo leak");
    play_alongside("with a 44.1 kHz program", "audiodemo play 660 1000 44100");

    // Rate conversion (#36): 1 s at 44.1 kHz lasts 1 s, every frame played
    d = desc(KOS_AUDIO_BUFFER_MAX, 0);
    d.format.rate = 44100;
    check("44.1 kHz: open", kos_audio_open(&d, &s), KOS_AUDIO_OK);
    {
        uint32_t queued = 0, phase = 0, step = phase_step(440, 44100), t0 = kos_uptime_ms(), ms;
        while (queued < 44100) {
            uint32_t n = 44100 - queued > 1024 ? 1024 : 44100 - queued;
            phase = tone(g_buf, n, phase, step);
            queued += (uint32_t)kos_audio_write(s, g_buf, n, 0);
        }
        check("44.1 kHz: drain", kos_audio_drain(s, KOS_AUDIO_FOREVER), KOS_AUDIO_OK);
        ms = kos_uptime_ms() - t0;
        kos_audio_status_t st = status(s, &rc);
        kos_printf("44.1 kHz: 44100 frames in %u ms, %u played, %u underruns\n", ms, st.played_lo, st.underruns);
        check("44.1 kHz: every frame played", (int32_t)st.played_lo, 44100);
        check("44.1 kHz: no underrun", (int32_t)st.underruns, 0);
        check_true("44.1 kHz: 1 s of sound lasts about 1 s", ms >= 950 && ms <= 1400);
    }
    check("44.1 kHz: close", kos_audio_close(s), KOS_AUDIO_OK);
    return summary("");
}
