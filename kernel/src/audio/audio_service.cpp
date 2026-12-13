// The PCM service behind <kos/audio.h> (#34). See audio_service.hpp and
// kernel/docs/audio_api.md (the contract) and kernel/docs/audio_service.md.

#include <audio/audio_service.hpp>

namespace kos { namespace audio {

namespace {

class Guard {
public:
    explicit Guard(Platform& p) : p_(p), t_(p.Lock()) {}
    ~Guard() { p_.Unlock(t_); }
private:
    Platform& p_;
    uint32_t t_;
};

void CopyBytes(void* dst, const void* src, uint32_t n) {
    uint8_t* d = static_cast<uint8_t*>(dst);
    const uint8_t* s = static_cast<const uint8_t*>(src);
    while (n--) *d++ = *s++;
}

void ZeroBytes(void* dst, uint32_t n) {
    uint8_t* d = static_cast<uint8_t*>(dst);
    while (n--) *d++ = 0;
}

bool ReservedZero(const uint32_t* r) { return !r[0] && !r[1] && !r[2] && !r[3]; }

uint32_t Min(uint32_t a, uint32_t b) { return a < b ? a : b; }

constexpr uint32_t kMaxFramesArg = 0x7FFFFFFFu;
constexpr uint32_t kCopyChunkFrames = 4096;   // frames copied per hold of the state lock

} // namespace

const char* StateName(uint32_t state) {
    switch (state) {
        case KOS_AUDIO_STATE_STOPPED:  return "stopped";
        case KOS_AUDIO_STATE_PLAYING:  return "playing";
        case KOS_AUDIO_STATE_DRAINING: return "draining";
        case KOS_AUDIO_STATE_ERROR:    return "error";
    }
    return "?";
}

bool Service::Device(Backend::Device* d) {
    if (!b_ || !b_->Describe(d)) return false;
    return d->rate == 48000 || d->rate == 44100;
}

int32_t Service::Lookup(kos_audio_stream_t h, uint32_t owner) const {
    const uint32_t slot = (h & 0xFF) - 1;
    if (h == KOS_AUDIO_NO_STREAM || slot >= kSlots) return -1;
    const Stream& s = slots_[slot];
    if (!s.used || s.gen != (h >> 8) || s.owner != owner) return -1;
    return (int32_t)slot;
}

int32_t Service::DeviceCount() {
    Backend::Device d;
    return Device(&d) ? 1 : 0;
}

int32_t Service::DeviceInfo(uint32_t index, kos_audio_device_info_t* out) {
    if (!out || out->struct_size < sizeof(kos_audio_device_info_t)) return KOS_AUDIO_E_INVALID;
    Backend::Device d;
    if (!Device(&d) || index != 0) return KOS_AUDIO_E_UNAVAILABLE;
    ZeroBytes(out, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->id = kDeviceId;
    out->flags = KOS_AUDIO_DEV_OUTPUT | KOS_AUDIO_DEV_DEFAULT;
    out->formats = KOS_AUDIO_FORMAT_BIT(KOS_AUDIO_FORMAT_S16LE);
    out->rates = d.rate == 48000 ? KOS_AUDIO_RATE_48000 : KOS_AUDIO_RATE_44100;
    out->channels_max = KOS_AUDIO_MAX_CHANNELS;          // mono is widened to stereo by the pump
    out->preferred.sample_format = KOS_AUDIO_FORMAT_S16LE;
    out->preferred.channels = 2;
    out->preferred.rate = d.rate;
    for (uint32_t i = 0; d.name && d.name[i] && i + 1 < KOS_AUDIO_NAME_MAX; ++i) out->name[i] = d.name[i];
    return KOS_AUDIO_OK;
}

int32_t Service::Open(const kos_audio_stream_desc_t* desc, kos_audio_stream_t* out) {
    if (!desc || !out || desc->struct_size < sizeof(kos_audio_stream_desc_t) || !ReservedZero(desc->reserved))
        return KOS_AUDIO_E_INVALID;
    if (desc->abi_version == 0 || desc->abi_version > KOS_AUDIO_ABI_VERSION || desc->flags != 0)
        return KOS_AUDIO_E_UNSUPPORTED;
    Backend::Device d;
    if (!Device(&d) || (desc->device != KOS_AUDIO_DEFAULT_DEVICE && desc->device != kDeviceId))
        return KOS_AUDIO_E_UNAVAILABLE;

    // Negotiation: 0 takes the device's value, anything else must be offered as asked
    const uint32_t format = desc->format.sample_format ? desc->format.sample_format : KOS_AUDIO_FORMAT_S16LE;
    const uint32_t channels = desc->format.channels ? desc->format.channels : 2;
    const uint32_t rate = desc->format.rate ? desc->format.rate : d.rate;
    if (format != KOS_AUDIO_FORMAT_S16LE || channels < 1 || channels > KOS_AUDIO_MAX_CHANNELS || rate != d.rate)
        return KOS_AUDIO_E_UNSUPPORTED;

    uint32_t buffer = desc->buffer_frames ? desc->buffer_frames : kDefaultBufferFrames;
    if (buffer < KOS_AUDIO_BUFFER_MIN) buffer = KOS_AUDIO_BUFFER_MIN;
    if (buffer > KOS_AUDIO_BUFFER_MAX) buffer = KOS_AUDIO_BUFFER_MAX;
    uint32_t start = desc->start_frames ? desc->start_frames : d.period_frames;
    if (start < 1) start = 1;
    if (start > buffer) start = buffer;
    const uint32_t frame_bytes = channels * 2;

    const uint32_t owner = p_->Owner();
    uint8_t* queue = static_cast<uint8_t*>(p_->Alloc(buffer * frame_bytes));
    if (!queue) return KOS_AUDIO_E_NO_MEMORY;

    int32_t result = KOS_AUDIO_E_LIMIT;
    {
        Guard g(*p_);
        uint32_t mine = 0, total = 0, free_slot = kSlots;
        for (uint32_t i = 0; i < kSlots; ++i) {
            if (slots_[i].used) { ++total; if (slots_[i].owner == owner) ++mine; }
            else if (free_slot == kSlots) free_slot = i;
        }
        if (mine < KOS_AUDIO_MAX_STREAMS && total < kMaxDeviceStreams && free_slot < kSlots) {
            Stream& s = slots_[free_slot];
            gen_ = (gen_ + 1) & 0xFFFFFFu;
            if (gen_ == 0) gen_ = 1;
            s = Stream{};
            s.used = true;
            s.gen = gen_;
            s.owner = owner;
            s.state = KOS_AUDIO_STATE_STOPPED;
            s.channels = channels;
            s.frame_bytes = frame_bytes;
            s.rate = rate;
            s.buffer_frames = buffer;
            s.start_frames = start;
            s.queue = queue;
            *out = Handle(free_slot, s.gen);
            queue = nullptr;
            result = KOS_AUDIO_OK;
        }
    }
    if (queue) p_->Free(queue);
    return result;
}

int32_t Service::StreamInfo(kos_audio_stream_t h, kos_audio_stream_info_t* out) {
    if (!out || out->struct_size < sizeof(kos_audio_stream_info_t)) return KOS_AUDIO_E_INVALID;
    Backend::Device d;
    const uint32_t period = Device(&d) ? d.period_frames : 0;
    Guard g(*p_);
    const int32_t i = Lookup(h, p_->Owner());
    if (i < 0) return KOS_AUDIO_E_HANDLE;
    const Stream& s = slots_[i];
    if (s.state == KOS_AUDIO_STATE_ERROR) return KOS_AUDIO_E_DEVICE;
    ZeroBytes(out, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->device = kDeviceId;
    out->format.sample_format = KOS_AUDIO_FORMAT_S16LE;
    out->format.channels = s.channels;
    out->format.rate = s.rate;
    out->buffer_frames = s.buffer_frames;
    out->period_frames = period;
    out->start_frames = s.start_frames;
    return KOS_AUDIO_OK;
}

int32_t Service::Write(kos_audio_stream_t h, const void* data, uint32_t frames, uint32_t timeout_ms) {
    if (frames > kMaxFramesArg || (frames && !data)) return KOS_AUDIO_E_INVALID;
    const uint32_t owner = p_->Owner();
    uint32_t seq0, frame_bytes;
    {
        Guard g(*p_);
        const int32_t i = Lookup(h, owner);
        if (i < 0) return KOS_AUDIO_E_HANDLE;
        if (slots_[i].state == KOS_AUDIO_STATE_ERROR) return KOS_AUDIO_E_DEVICE;
        seq0 = slots_[i].stop_seq;
        frame_bytes = slots_[i].frame_bytes;
    }
    if (!frames) return 0;
    // A buffer that wraps past the end of the 32-bit address space is a mistake
    if (sizeof(void*) == 4 &&
        (uint64_t)(uintptr_t)data + (uint64_t)frames * frame_bytes - 1 > 0xFFFFFFFFull)
        return KOS_AUDIO_E_INVALID;

    const uint8_t* src = static_cast<const uint8_t*>(data);
    uint32_t done = 0;
    const uint32_t t0 = p_->NowMs();
    for (;;) {
        bool room_left = false;
        {
            Guard g(*p_);
            const int32_t i = Lookup(h, owner);
            if (i < 0) return done ? (int32_t)done : KOS_AUDIO_E_HANDLE;   // closed meanwhile
            Stream& s = slots_[i];
            if (s.state == KOS_AUDIO_STATE_ERROR) return done ? (int32_t)done : KOS_AUDIO_E_DEVICE;
            if (s.stop_seq != seq0) return (int32_t)done;                  // stopped meanwhile
            const uint32_t n = Min(Min(frames - done, s.buffer_frames - s.count), kCopyChunkFrames);
            if (n) {
                uint32_t tail = (s.head + s.count) % s.buffer_frames;
                const uint32_t first = Min(n, s.buffer_frames - tail);
                CopyBytes(s.queue + tail * frame_bytes, src + (uint64_t)done * frame_bytes, first * frame_bytes);
                if (n > first)
                    CopyBytes(s.queue, src + (uint64_t)(done + first) * frame_bytes, (n - first) * frame_bytes);
                s.count += n;
                done += n;
                if (s.state == KOS_AUDIO_STATE_STOPPED && s.count >= s.start_frames) s.state = KOS_AUDIO_STATE_PLAYING;
            }
            room_left = s.count < s.buffer_frames;
        }
        if (done == frames) return (int32_t)done;
        if (room_left) continue;                                          // more fits: next chunk
        if (timeout_ms == 0) return (int32_t)done;
        if (timeout_ms != KOS_AUDIO_FOREVER && p_->NowMs() - t0 >= timeout_ms) return (int32_t)done;
        p_->Sleep(kWaitStepMs);
    }
}

int32_t Service::Status(kos_audio_stream_t h, kos_audio_status_t* out) {
    if (!out || out->struct_size < sizeof(kos_audio_status_t)) return KOS_AUDIO_E_INVALID;
    Guard g(*p_);
    const int32_t i = Lookup(h, p_->Owner());
    if (i < 0) return KOS_AUDIO_E_HANDLE;
    const Stream& s = slots_[i];
    uint64_t played = s.played_base;
    uint32_t in_hw = 0;
    if (s.hw_open) {
        in_hw = s.hw_unplayed < s.hw_handed ? s.hw_unplayed : (uint32_t)s.hw_handed;
        played += s.hw_handed - in_hw;
    }
    ZeroBytes(out, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->state = s.state;
    out->queued_frames = s.count;
    out->free_frames = s.buffer_frames - s.count;
    out->played_lo = (uint32_t)played;
    out->played_hi = (uint32_t)(played >> 32);
    out->underruns = s.underruns_base + (s.hw_open ? s.hw_underruns : 0);
    out->delay_frames = s.count + in_hw;
    return s.state == KOS_AUDIO_STATE_ERROR ? KOS_AUDIO_E_DEVICE : KOS_AUDIO_OK;
}

int32_t Service::Wait(kos_audio_stream_t h, uint32_t min_free, uint32_t timeout_ms) {
    const uint32_t owner = p_->Owner();
    {
        Guard g(*p_);
        const int32_t i = Lookup(h, owner);
        if (i < 0) return KOS_AUDIO_E_HANDLE;
        if (min_free < 1 || min_free > slots_[i].buffer_frames) return KOS_AUDIO_E_INVALID;
    }
    const uint32_t t0 = p_->NowMs();
    for (;;) {
        {
            Guard g(*p_);
            const int32_t i = Lookup(h, owner);
            if (i < 0) return KOS_AUDIO_E_HANDLE;
            const Stream& s = slots_[i];
            if (s.state == KOS_AUDIO_STATE_ERROR) return KOS_AUDIO_E_DEVICE;
            // (A stop empties the queue, so it also ends the wait)
            const uint32_t free_frames = s.buffer_frames - s.count;
            if (free_frames >= min_free) return (int32_t)free_frames;
        }
        if (timeout_ms == 0) return 0;
        if (timeout_ms != KOS_AUDIO_FOREVER && p_->NowMs() - t0 >= timeout_ms) return 0;
        p_->Sleep(kWaitStepMs);
    }
}

int32_t Service::Drain(kos_audio_stream_t h, uint32_t timeout_ms) {
    const uint32_t owner = p_->Owner();
    uint32_t seq0;
    {
        Guard g(*p_);
        const int32_t i = Lookup(h, owner);
        if (i < 0) return KOS_AUDIO_E_HANDLE;
        Stream& s = slots_[i];
        if (s.state == KOS_AUDIO_STATE_ERROR) return KOS_AUDIO_E_DEVICE;
        if (s.state == KOS_AUDIO_STATE_STOPPED && s.count == 0) return KOS_AUDIO_OK;
        s.state = KOS_AUDIO_STATE_DRAINING;      // also starts a stream short of start_frames
        seq0 = s.stop_seq;
    }
    const uint32_t t0 = p_->NowMs();
    for (;;) {
        {
            Guard g(*p_);
            const int32_t i = Lookup(h, owner);
            if (i < 0) return KOS_AUDIO_E_HANDLE;
            const Stream& s = slots_[i];
            if (s.stop_seq != seq0) return KOS_AUDIO_E_STOPPED;
            if (s.state == KOS_AUDIO_STATE_ERROR) return KOS_AUDIO_E_DEVICE;
            if (s.state == KOS_AUDIO_STATE_STOPPED) return KOS_AUDIO_OK;
        }
        if (timeout_ms == 0) return KOS_AUDIO_E_TIMEOUT;
        if (timeout_ms != KOS_AUDIO_FOREVER && p_->NowMs() - t0 >= timeout_ms) return KOS_AUDIO_E_TIMEOUT;
        p_->Sleep(kWaitStepMs);
    }
}

void Service::EndSession(uint32_t i) {
    const uint32_t unplayed = b_->Unplayed();
    const uint32_t underruns = b_->Underruns();
    b_->Close();
    Guard g(*p_);
    Stream& s = slots_[i];
    s.played_base += s.hw_handed - (unplayed < s.hw_handed ? unplayed : s.hw_handed);
    s.underruns_base += underruns;
    s.hw_open = s.hw_started = s.hw_eod = false;
    s.hw_handed = 0;
    s.hw_unplayed = s.hw_underruns = 0;
}

int32_t Service::StopLocked(kos_audio_stream_t h, bool close) {
    const uint32_t owner = p_->Owner();
    {
        Guard g(*p_);
        const int32_t i = Lookup(h, owner);
        if (i < 0) return KOS_AUDIO_E_HANDLE;
        if (!close && slots_[i].state == KOS_AUDIO_STATE_ERROR) return KOS_AUDIO_E_DEVICE;
    }
    // Silence the hardware now, in this thread
    p_->LockHw();
    int32_t i;
    bool hw;
    {
        Guard g(*p_);
        i = Lookup(h, owner);
        if (i < 0) { p_->UnlockHw(); return KOS_AUDIO_E_HANDLE; }   // closed by another thread
        Stream& s = slots_[i];
        s.head = s.count = 0;
        ++s.stop_seq;
        if (s.state != KOS_AUDIO_STATE_ERROR) s.state = KOS_AUDIO_STATE_STOPPED;
        hw = s.hw_open;
    }
    if (hw) EndSession((uint32_t)i);
    uint8_t* queue = nullptr;
    if (close) {
        Guard g(*p_);
        Stream& s = slots_[i];
        queue = s.queue;
        s.queue = nullptr;
        s.used = false;
        ++s.stop_seq;
    }
    p_->UnlockHw();
    if (queue) p_->Free(queue);
    return KOS_AUDIO_OK;
}

int32_t Service::Stop(kos_audio_stream_t h) { return StopLocked(h, false); }
int32_t Service::Close(kos_audio_stream_t h) { return StopLocked(h, true); }

uint32_t Service::Pump() {
    if (!p_ || !b_) return 50;
    uint32_t sleep = 20;                                  // idle: nothing to feed
    p_->LockHw();
    // Stop and Close need the hardware lock: no stream goes away during this step
    for (uint32_t i = 0; i < kSlots; ++i) {
        Stream& s = slots_[i];
        bool want, open;
        {
            Guard g(*p_);
            if (!s.used) continue;
            want = s.state == KOS_AUDIO_STATE_PLAYING || s.state == KOS_AUDIO_STATE_DRAINING;
            open = s.hw_open;
        }
        if (want && !open) {
            if (!b_->Open()) {
                Guard g(*p_);
                s.state = KOS_AUDIO_STATE_ERROR;
                p_->Log("audio: cannot open the output: stream in error");
                continue;
            }
            Guard g(*p_);
            s.hw_open = true;
            s.hw_started = s.hw_eod = false;
            s.hw_handed = 0;
            s.hw_unplayed = s.hw_underruns = 0;
            open = true;
        }
        if (!open) continue;
        sleep = kWaitStepMs;
        if (b_->Failed()) {
            EndSession(i);
            Guard g(*p_);
            s.state = KOS_AUDIO_STATE_ERROR;
            p_->Log("audio: the output failed: stream in error");
            continue;
        }

        // Queue -> hardware ring, widening mono to stereo: as much as the
        // ring takes, since the next step may come late
        uint32_t moved = 0;
        for (;;) {
            uint32_t n;
            const uint32_t hw_free = b_->Free();
            {
                Guard g(*p_);
                n = Min(Min(hw_free, s.count), kStageFrames);
                for (uint32_t k = 0; k < n; ++k) {
                    const int16_t* f = reinterpret_cast<const int16_t*>(s.queue + ((s.head + k) % s.buffer_frames) * s.frame_bytes);
                    stage_[2 * k] = f[0];
                    stage_[2 * k + 1] = s.channels == 2 ? f[1] : f[0];
                }
                s.head = (s.head + n) % s.buffer_frames;
                s.count -= n;
            }
            if (!n) break;
            const uint32_t w = b_->Write(stage_, n);
            moved += w;
            Guard g(*p_);
            s.hw_handed += w;
            s.hw_eod = false;
            if (w < n) break;
        }
        bool draining, empty;
        {
            Guard g(*p_);
            draining = s.state == KOS_AUDIO_STATE_DRAINING;
            empty = s.count == 0;
        }
        if (!s.hw_started && moved) {
            if (!b_->Start()) {
                EndSession(i);
                Guard g(*p_);
                s.state = KOS_AUDIO_STATE_ERROR;
                p_->Log("audio: the output did not start: stream in error");
                continue;
            }
            Guard g(*p_);
            s.hw_started = true;
        }
        if (draining && empty) {
            if (!s.hw_eod) {
                b_->EndOfData();
                Guard g(*p_);
                s.hw_eod = true;
            }
            if (b_->Drained()) {
                EndSession(i);
                Guard g(*p_);
                // A write that came in meanwhile is played by a new session
                if (s.state == KOS_AUDIO_STATE_DRAINING && s.count == 0) s.state = KOS_AUDIO_STATE_STOPPED;
                continue;
            }
        }
        const uint32_t unplayed = b_->Unplayed();
        const uint32_t underruns = b_->Underruns();
        Guard g(*p_);
        s.hw_unplayed = unplayed;
        s.hw_underruns = underruns;
    }
    p_->UnlockHw();
    return sleep;
}

uint32_t Service::ProcessExit(uint32_t owner) {
    if (!p_) return 0;
    kos_audio_stream_t mine[kSlots];
    uint32_t n = 0;
    {
        Guard g(*p_);
        for (uint32_t i = 0; i < kSlots; ++i)
            if (slots_[i].used && slots_[i].owner == owner) mine[n++] = Handle(i, slots_[i].gen);
    }
    uint32_t closed = 0;
    for (uint32_t k = 0; k < n; ++k) {
        // Close as the owner: look the stream up with its owner, not the caller
        p_->LockHw();
        int32_t i;
        bool hw;
        {
            Guard g(*p_);
            i = Lookup(mine[k], owner);
            if (i < 0) { p_->UnlockHw(); continue; }
            Stream& s = slots_[i];
            s.head = s.count = 0;
            ++s.stop_seq;
            hw = s.hw_open;
        }
        if (hw) EndSession((uint32_t)i);
        uint8_t* queue;
        {
            Guard g(*p_);
            Stream& s = slots_[i];
            queue = s.queue;
            s.queue = nullptr;
            s.used = false;
        }
        p_->UnlockHw();
        if (queue) p_->Free(queue);
        ++closed;
    }
    if (closed) p_->Log("audio: closed stream(s) left open by an exiting process");
    return closed;
}

uint32_t Service::OpenStreams() {
    if (!p_) return 0;
    Guard g(*p_);
    uint32_t n = 0;
    for (uint32_t i = 0; i < kSlots; ++i) if (slots_[i].used) ++n;
    return n;
}

}} // namespace
