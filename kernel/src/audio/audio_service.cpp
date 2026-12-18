// The PCM service behind <kos/audio.h> (#34) and its mixer (#35). See
// audio_service.hpp and kernel/docs/audio_api.md (the contract and
// "Implementation").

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
uint64_t Max64(uint64_t a, uint64_t b) { return a > b ? a : b; }
uint64_t Min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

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

int32_t Service::Lookup(kos_audio_stream_t h, uint32_t owner, bool include_closing) const {
    const uint32_t slot = (h & 0xFF) - 1;
    if (h == KOS_AUDIO_NO_STREAM || slot >= kSlots) return -1;
    const Stream& s = slots_[slot];
    if (!s.used || (!include_closing && s.closing) || s.gen != (h >> 8) || s.owner != owner) return -1;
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
    // Its own rate, and the other one converted by the service (#36)
    out->rates = KOS_AUDIO_RATE_44100 | KOS_AUDIO_RATE_48000;
    out->channels_max = KOS_AUDIO_MAX_CHANNELS;          // mono is widened to stereo by the mixer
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
    if (format != KOS_AUDIO_FORMAT_S16LE || channels < 1 || channels > KOS_AUDIO_MAX_CHANNELS ||
        (rate != 44100 && rate != 48000))
        return KOS_AUDIO_E_UNSUPPORTED;

    uint32_t buffer = desc->buffer_frames ? desc->buffer_frames : kDefaultBufferFrames;
    if (buffer < KOS_AUDIO_BUFFER_MIN) buffer = KOS_AUDIO_BUFFER_MIN;
    if (buffer > KOS_AUDIO_BUFFER_MAX) buffer = KOS_AUDIO_BUFFER_MAX;
    uint32_t start = desc->start_frames ? desc->start_frames : d.period_frames;
    if (start < 1) start = 1;
    if (start > buffer) start = buffer;
    const uint32_t frame_bytes = channels * 2;
    // One block: the queue, then the history the mixer keeps of what it gave
    // the hardware (stereo, the ring's length)
    const uint32_t queue_bytes = (buffer * frame_bytes + 15) & ~15u;
    const uint32_t hist_frames = d.ring_frames ? d.ring_frames : kDefaultRingFrames;

    const uint32_t owner = p_->Owner();
    uint8_t* queue = static_cast<uint8_t*>(p_->Alloc(queue_bytes + hist_frames * 4));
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
            gen_ = (gen_ + 1) & 0x7FFFFFu;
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
            s.hist = reinterpret_cast<int16_t*>(queue + queue_bytes);
            s.hist_frames = hist_frames;
            s.volume = KOS_AUDIO_VOLUME_UNITY;
            s.rs = rate != d.rate;
            s.rs_in = rate;
            s.rs_out = d.rate;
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
    Stream& s = slots_[i];
    // Counts in the stream's own frames; the device's are converted
    const uint32_t unplayed = UnplayedLocked(s);
    uint64_t played = s.played_base + s.in_taken - Min64(ToStream(s, unplayed), s.in_taken);
    if (played < s.played_shown) played = s.played_shown;
    s.played_shown = played;
    // A frame written now comes after everything the device holds
    const uint32_t lead = s.joined ? (uint32_t)(mix_pos_ - play_pos_) : 0;
    ZeroBytes(out, sizeof(*out));
    out->struct_size = sizeof(*out);
    out->state = s.state;
    out->queued_frames = s.count;
    out->free_frames = s.buffer_frames - s.count;
    out->played_lo = (uint32_t)played;
    out->played_hi = (uint32_t)(played >> 32);
    out->underruns = s.underruns;
    out->delay_frames = s.count + (uint32_t)ToStream(s, lead > unplayed ? lead : unplayed);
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

// ---- Stop, close, volume -------------------------------------------------

void* Service::StopSlot(uint32_t i, bool close) {
    bool joined, others = false;
    {
        Guard g(*p_);
        Stream& s = slots_[i];
        ClearQueue(s);
        ++s.stop_seq;
        if (s.state != KOS_AUDIO_STATE_ERROR) s.state = KOS_AUDIO_STATE_STOPPED;
        joined = s.joined;
        for (uint32_t k = 0; k < kSlots; ++k)
            if (k != i && slots_[k].used && slots_[k].joined) others = true;
    }
    if (joined) {
        if (others) {
            // The others play on: take this stream out of what is not heard yet
            Remix((int32_t)i, 0, 0xFFFFFFFFu);
            Guard g(*p_);
            LeaveLocked(i);
        } else {
            CloseDevice(false);                      // alone: silence the hardware
        }
    }
    if (!close) return nullptr;
    Guard g(*p_);
    Stream& s = slots_[i];
    void* block = s.queue;
    s.queue = nullptr;
    s.hist = nullptr;
    s.used = false;
    ++s.stop_seq;
    return block;
}

int32_t Service::StopLocked(kos_audio_stream_t h, bool close) {
    const uint32_t owner = p_->Owner();
    {
        Guard g(*p_);
        const int32_t i = Lookup(h, owner);
        if (i < 0) return KOS_AUDIO_E_HANDLE;
        if (!close && slots_[i].state == KOS_AUDIO_STATE_ERROR) return KOS_AUDIO_E_DEVICE;
    }
    // Silence it now, in this thread
    p_->LockHw();
    int32_t i;
    {
        Guard g(*p_);
        i = Lookup(h, owner);
    }
    if (i < 0) { p_->UnlockHw(); return KOS_AUDIO_E_HANDLE; }   // closed by another thread
    void* block = StopSlot((uint32_t)i, close);
    p_->UnlockHw();
    if (block) p_->Free(block);
    return KOS_AUDIO_OK;
}

int32_t Service::Stop(kos_audio_stream_t h) { return StopLocked(h, false); }
int32_t Service::Close(kos_audio_stream_t h) { return StopLocked(h, true); }

int32_t Service::CloseDeferred(kos_audio_stream_t h) {
    Guard g(*p_);
    const int32_t i = Lookup(h, p_->Owner());
    if (i < 0) return KOS_AUDIO_E_HANDLE;
    slots_[i].closing = true;
    return KOS_AUDIO_OK;
}

int32_t Service::SetVolume(kos_audio_stream_t h, uint32_t volume, uint32_t muted) {
    if (volume > KOS_AUDIO_VOLUME_UNITY || muted > 1) return KOS_AUDIO_E_INVALID;
    const uint32_t owner = p_->Owner();
    p_->LockHw();
    bool remix = false;
    int32_t rc = KOS_AUDIO_OK;
    {
        Guard g(*p_);
        const int32_t i = Lookup(h, owner);
        if (i < 0) rc = KOS_AUDIO_E_HANDLE;
        else if (slots_[i].state == KOS_AUDIO_STATE_ERROR) rc = KOS_AUDIO_E_DEVICE;
        else {
            Stream& s = slots_[i];
            remix = s.joined && (s.volume != volume || s.muted != (muted != 0));
            s.volume = volume;
            s.muted = muted != 0;
        }
    }
    if (remix) Remix(-1, 0, 0xFFFFFFFFu);        // heard within a period, not after the whole ring
    p_->UnlockHw();
    return rc;
}

int32_t Service::GetVolume(kos_audio_stream_t h, uint32_t* volume, uint32_t* muted) {
    Guard g(*p_);
    const int32_t i = Lookup(h, p_->Owner());
    if (i < 0) return KOS_AUDIO_E_HANDLE;
    if (slots_[i].state == KOS_AUDIO_STATE_ERROR) return KOS_AUDIO_E_DEVICE;
    if (volume) *volume = slots_[i].volume;
    if (muted) *muted = slots_[i].muted ? 1 : 0;
    return KOS_AUDIO_OK;
}

int32_t Service::SetMasterVolume(uint32_t device, uint32_t volume, uint32_t muted) {
    Backend::Device d;
    if (!Device(&d) || (device != KOS_AUDIO_DEFAULT_DEVICE && device != kDeviceId)) return KOS_AUDIO_E_UNAVAILABLE;
    if (volume > KOS_AUDIO_VOLUME_UNITY || muted > 1) return KOS_AUDIO_E_INVALID;
    p_->LockHw();
    bool changed;
    {
        Guard g(*p_);
        changed = master_volume_ != volume || master_muted_ != (muted != 0);
        master_volume_ = volume;
        master_muted_ = muted != 0;
    }
    if (changed && dev_open_) Remix(-1, 0, 0xFFFFFFFFu);
    p_->UnlockHw();
    return KOS_AUDIO_OK;
}

int32_t Service::GetMasterVolume(uint32_t device, uint32_t* volume, uint32_t* muted) {
    Backend::Device d;
    if (!Device(&d) || (device != KOS_AUDIO_DEFAULT_DEVICE && device != kDeviceId)) return KOS_AUDIO_E_UNAVAILABLE;
    Guard g(*p_);
    if (volume) *volume = master_volume_;
    if (muted) *muted = master_muted_ ? 1 : 0;
    return KOS_AUDIO_OK;
}

// ---- The mixer ------------------------------------------------------------

bool Service::Behind(const Stream& s) const {
    return s.joined && !s.starving && s.nruns && s.runs[s.nruns - 1].end < mix_pos_;
}

uint32_t Service::UnplayedLocked(const Stream& s) const {
    uint64_t n = 0;
    for (uint32_t k = 0; k < s.nruns; ++k) {
        const uint64_t a = Max64(s.runs[k].start, play_pos_);
        if (s.runs[k].end > a) n += s.runs[k].end - a;
    }
    return (uint32_t)Min64(n, s.handed);
}

void Service::ClearQueue(Stream& s) {
    s.head = s.count = 0;
    s.rs_have = false;                           // the next sound starts afresh
    s.rs_phase = s.rs_skip = 0;
}

uint64_t Service::ToStream(const Stream& s, uint64_t device_frames) {
    if (!s.rs) return device_frames;
    return (device_frames * s.rs_in + s.rs_out - 1) / s.rs_out;
}

void Service::PeekFrame(const Stream& s, int16_t out[2]) const {
    const int16_t* f = reinterpret_cast<const int16_t*>(s.queue + s.head * s.frame_bytes);
    out[0] = f[0];
    out[1] = s.channels == 2 ? f[1] : f[0];      // mono to both channels
}

void Service::PopFrame(Stream& s, int16_t out[2]) {
    PeekFrame(s, out);
    s.head = (s.head + 1) % s.buffer_frames;
    --s.count;
    ++s.in_taken;
}

uint32_t Service::AvailLocked(const Stream& s) const {
    if (!s.rs) return s.count;
    // Output j needs the queued frame after the one it starts from:
    // p + j * in < c * out, c = frames queued after x0 (one more, the last
    // one held, when draining)
    int64_t c;
    uint64_t p;
    if (!s.rs_have) {
        if (!s.count) return 0;
        c = (int64_t)s.count - 1;
        p = 0;
    } else {
        c = (int64_t)s.count - s.rs_skip;
        p = s.rs_phase;
    }
    if (s.state == KOS_AUDIO_STATE_DRAINING) ++c;
    if (c <= 0) return 0;
    const uint64_t num = (uint64_t)c * s.rs_out;
    if (num <= p) return 0;
    return (uint32_t)Min64((num - p - 1) / s.rs_in + 1, 0x7FFFFFFFu);
}

uint32_t Service::TakeLocked(uint32_t i, uint64_t at, uint32_t n) {
    if (!n) return 0;
    Stream& s = slots_[i];
    uint32_t k = 0;
    if (!s.rs) {
        for (; k < n && s.count; ++k) {
            int16_t* o = s.hist + ((at + k) % s.hist_frames) * 2;
            PopFrame(s, o);
        }
    } else {
        // Linear interpolation, the phase kept from block to block: no step
        // at block edges, no drift (the step is in/out exactly)
        const bool flush = s.state == KOS_AUDIO_STATE_DRAINING;
        while (s.rs_skip && s.count) { PopFrame(s, s.rs_x0); --s.rs_skip; }
        if (!s.rs_skip && !s.rs_have && s.count) { PopFrame(s, s.rs_x0); s.rs_have = true; s.rs_phase = 0; }
        while (k < n && s.rs_have && !s.rs_skip) {
            int16_t x1[2];
            if (s.count) PeekFrame(s, x1);
            else if (flush) { x1[0] = s.rs_x0[0]; x1[1] = s.rs_x0[1]; }   // the last frame, held
            else break;
            int16_t* o = s.hist + ((at + k) % s.hist_frames) * 2;
            for (int c = 0; c < 2; ++c) {
                const int64_t v = (int64_t)s.rs_x0[c] * s.rs_out + ((int64_t)x1[c] - s.rs_x0[c]) * s.rs_phase;
                o[c] = (int16_t)((v >= 0 ? v + s.rs_out / 2 : v - (int64_t)(s.rs_out / 2)) / (int64_t)s.rs_out);
            }
            ++k;
            s.rs_phase += s.rs_in;
            while (s.rs_phase >= s.rs_out) {
                s.rs_phase -= s.rs_out;
                if (s.count) PopFrame(s, s.rs_x0);
                else if (flush) { s.rs_have = false; s.rs_phase = 0; break; }   // the end of its sound
                else ++s.rs_skip;                // passed a frame not written yet
            }
        }
    }
    if (!k) return 0;
    s.handed += k;
    s.starving = false;
    if (s.nruns && s.runs[s.nruns - 1].end == at) {
        s.runs[s.nruns - 1].end += k;
        return k;
    }
    if (s.nruns == kRuns) {
        // Many gaps not heard yet: merge the two oldest runs. The gap between
        // them then counts as not played until the device has passed it.
        s.runs[0].end = s.runs[1].end;
        for (uint32_t m = 1; m + 1 < kRuns; ++m) s.runs[m] = s.runs[m + 1];
        --s.nruns;
    }
    s.runs[s.nruns++] = Run{at, at + k};
    return k;
}

void Service::TruncateLocked(uint32_t i, uint64_t at) {
    Stream& s = slots_[i];
    uint64_t dropped = 0;
    uint32_t keep = 0;
    for (uint32_t k = 0; k < s.nruns; ++k) {
        Run r = s.runs[k];
        if (r.start >= at) { dropped += r.end - r.start; continue; }
        if (r.end > at) { dropped += r.end - at; r.end = at; }
        s.runs[keep++] = r;
    }
    s.nruns = keep;
    s.handed -= Min64(dropped, s.handed);
    s.in_taken -= Min64(ToStream(s, dropped), s.in_taken);
}

void Service::Render(uint64_t from, uint32_t n) {
    for (uint32_t k = 0; k < 2 * n; ++k) acc_[k] = 0;
    const uint64_t to = from + n;
    for (uint32_t i = 0; i < kSlots; ++i) {
        const Stream& s = slots_[i];
        if (!s.used || !s.joined || s.muted || master_muted_) continue;
        const int64_t gain = (int64_t)(((uint64_t)s.volume * master_volume_) >> 16);
        if (!gain) continue;
        for (uint32_t r = 0; r < s.nruns; ++r) {
            const uint64_t a = Max64(s.runs[r].start, from), b = Min64(s.runs[r].end, to);
            for (uint64_t p = a; p < b; ++p) {
                const int16_t* h = s.hist + (p % s.hist_frames) * 2;
                int32_t* o = acc_ + (p - from) * 2;
                if (gain == KOS_AUDIO_VOLUME_UNITY) { o[0] += h[0]; o[1] += h[1]; }
                else { o[0] += (int32_t)((h[0] * gain) >> 16); o[1] += (int32_t)((h[1] * gain) >> 16); }
            }
        }
    }
    // Saturation: the sum of several streams may leave the 16-bit range
    for (uint32_t k = 0; k < 2 * n; ++k) {
        int32_t v = acc_[k];
        if (v > 32767) { v = 32767; ++clipped_; }
        else if (v < -32768) { v = -32768; ++clipped_; }
        stage_[k] = (int16_t)v;
    }
}

void Service::JoinLocked(uint32_t i) {
    Stream& s = slots_[i];
    if (!s.joined) { s.nruns = 0; s.handed = 0; s.in_taken = 0; }
    s.joined = true;
    s.starving = false;
}

void Service::LeaveLocked(uint32_t i) {
    Stream& s = slots_[i];
    s.played_base += s.in_taken;
    s.handed = s.in_taken = 0;
    s.nruns = 0;
    s.joined = s.starving = false;              // the converter goes on where it was
}

bool Service::OpenDevice() {
    Backend::Device d;
    if (!Device(&d) || !b_->Open()) return false;
    Guard g(*p_);
    dev_open_ = true;
    dev_started_ = dev_eod_ = false;
    mix_pos_ = play_pos_ = 0;
    period_ = d.period_frames;
    ring_ = d.ring_frames ? d.ring_frames : kDefaultRingFrames;
    return true;
}

void Service::CloseDevice(bool error) {
    const uint32_t lead = b_->Unplayed();
    b_->Close();
    Guard g(*p_);
    play_pos_ = mix_pos_ - Min64(lead, mix_pos_);
    for (uint32_t i = 0; i < kSlots; ++i) {
        Stream& s = slots_[i];
        if (!s.used || !s.joined) continue;
        s.in_taken -= Min64(ToStream(s, UnplayedLocked(s)), s.in_taken);   // never heard
        LeaveLocked(i);
        if (error) s.state = KOS_AUDIO_STATE_ERROR;
    }
    dev_open_ = dev_started_ = dev_eod_ = false;
}

uint32_t Service::Remix(int32_t exclude, uint32_t join_mask, uint32_t max_drop) {
    if (!dev_open_ || !max_drop) return 0;
    for (uint32_t i = 0; i < kSlots; ++i)        // no further back than the histories go
        if (slots_[i].used && slots_[i].joined)
            max_drop = Min(max_drop, slots_[i].hist_frames > period_ ? slots_[i].hist_frames - period_ : 0);
    const uint32_t d = b_->Rewind(period_, max_drop);
    const uint64_t to = mix_pos_;
    uint64_t at;
    // Where each joining stream goes on: right after its own last frame
    // (its history replays before that), and from there without a hole
    uint64_t next[kSlots];
    {
        Guard g(*p_);
        mix_pos_ -= d;
        at = mix_pos_;
        if (exclude >= 0) TruncateLocked((uint32_t)exclude, at);
        for (uint32_t i = 0; i < kSlots; ++i) {
            const Stream& s = slots_[i];
            next[i] = !(join_mask & (1u << i)) ? ~0ull : s.nruns ? Max64(at, s.runs[s.nruns - 1].end) : at;
        }
    }
    while (at < to) {
        const uint32_t n = (uint32_t)Min64(to - at, kStageFrames);
        if (join_mask) {
            // With too little queued a stream stays behind; it joins again
            // with its next write
            Guard g(*p_);
            for (uint32_t i = 0; i < kSlots; ++i) {
                if (next[i] < at || next[i] >= at + n) continue;
                const uint32_t want = (uint32_t)(at + n - next[i]);
                const uint32_t c = TakeLocked(i, next[i], Min(want, AvailLocked(slots_[i])));
                next[i] = c == want ? next[i] + c : ~0ull;
            }
        }
        Render(at, n);
        const uint32_t w = b_->Write(stage_, n);
        Guard g(*p_);
        mix_pos_ = at + w;
        if (w) dev_eod_ = false;
        if (w < n) {                             // not expected: it was just taken back
            for (uint32_t i = 0; i < kSlots; ++i) if (slots_[i].used && slots_[i].joined) TruncateLocked(i, mix_pos_);
            break;
        }
        at += n;
    }
    return d;
}

uint32_t Service::Step() {
    // Who wants the device
    uint32_t joiners = 0, joined = 0;
    {
        Guard g(*p_);
        for (uint32_t i = 0; i < kSlots; ++i) {
            Stream& s = slots_[i];
            if (!s.used || (s.state != KOS_AUDIO_STATE_PLAYING && s.state != KOS_AUDIO_STATE_DRAINING)) continue;
            if (s.joined) ++joined;
            if (AvailLocked(s) && (!s.joined || s.starving || Behind(s))) joiners |= 1u << i;
            if (!s.joined && !AvailLocked(s) && s.state == KOS_AUDIO_STATE_DRAINING) {
                s.state = KOS_AUDIO_STATE_STOPPED;
                ClearQueue(s);                       // a frame too few to make one device frame
            }
        }
    }
    if (!joined && !joiners) {
        if (dev_open_) CloseDevice(false);
        return 20;                               // idle
    }
    if (!dev_open_ && !OpenDevice()) {
        {
            Guard g(*p_);
            for (uint32_t i = 0; i < kSlots; ++i) if (joiners & (1u << i)) slots_[i].state = KOS_AUDIO_STATE_ERROR;
        }
        p_->Log("audio: cannot open the output: stream in error");
        return 20;
    }
    if (b_->Failed()) {
        CloseDevice(true);
        p_->Log("audio: the output failed: stream in error");
        return kWaitStepMs;
    }

    // Streams starting, back after running dry, or behind the mix (they had
    // less than the hardware holds): mix them into what is not heard yet,
    // right after their last frame, instead of after the whole ring
    if (joiners) {
        {
            Guard g(*p_);
            for (uint32_t i = 0; i < kSlots; ++i) if (joiners & (1u << i)) JoinLocked(i);
        }
        if (dev_started_) Remix(-1, joiners, 0xFFFFFFFFu);
    }

    // Mix: wait for every playing stream, but not past half the ring, so a
    // slow program does not hold the others up
    uint32_t moved = 0;
    for (;;) {
        const uint32_t room = b_->Free();
        const uint32_t lead = b_->Unplayed();
        uint32_t n;
        {
            Guard g(*p_);
            uint32_t wait_n = room, most = 0;
            bool waiting = false;
            for (uint32_t i = 0; i < kSlots; ++i) {
                const Stream& s = slots_[i];
                if (!s.used || !s.joined) continue;
                const uint32_t avail = Behind(s) ? 0 : AvailLocked(s);
                if (avail > most) most = avail;
                if (s.state == KOS_AUDIO_STATE_PLAYING && !s.starving) { waiting = true; wait_n = Min(wait_n, avail); }
            }
            n = waiting ? wait_n : Min(room, most);
            if (!n && lead < ring_ / 2) n = Min(room, most);
            n = Min(n, kStageFrames);
            for (uint32_t i = 0; n && i < kSlots; ++i) {
                Stream& s = slots_[i];
                if (!s.used || !s.joined) continue;
                const bool was_dry = s.starving;
                const uint32_t c = Behind(s) ? 0 : TakeLocked(i, mix_pos_, Min(n, AvailLocked(s)));
                // Short of this block while playing: a gap in its sound
                if (c < n && s.state == KOS_AUDIO_STATE_PLAYING && (c || !was_dry)) { ++s.underruns; s.starving = true; }
            }
        }
        if (!n) break;
        Render(mix_pos_, n);
        const uint32_t w = b_->Write(stage_, n);
        {
            Guard g(*p_);
            mix_pos_ += w;
            if (w) dev_eod_ = false;
            if (w < n) for (uint32_t i = 0; i < kSlots; ++i) if (slots_[i].used && slots_[i].joined) TruncateLocked(i, mix_pos_);
        }
        moved += w;
        if (w < n) { p_->Log("audio: the output took fewer frames than it had room for"); break; }
    }
    if (moved && !dev_started_) {
        if (!b_->Start()) {
            CloseDevice(true);
            p_->Log("audio: the output did not start: stream in error");
            return kWaitStepMs;
        }
        dev_started_ = true;
    }

    // Where the device is; streams that ran dry with it
    const uint32_t lead = b_->Unplayed();
    bool need_data = false;
    {
        Guard g(*p_);
        play_pos_ = mix_pos_ - Min64(lead, mix_pos_);
        for (uint32_t i = 0; i < kSlots; ++i) {
            Stream& s = slots_[i];
            if (!s.used || !s.joined) continue;
            uint32_t k = 0;                      // forget runs already heard
            while (k < s.nruns && s.runs[k].end <= play_pos_) ++k;
            for (uint32_t m = k; m < s.nruns; ++m) s.runs[m - k] = s.runs[m];
            s.nruns -= k;
            if (s.state == KOS_AUDIO_STATE_PLAYING) {
                need_data = true;
                if (!AvailLocked(s) && !lead && !s.starving) { ++s.underruns; s.starving = true; }
            } else if (AvailLocked(s)) {
                need_data = true;                // draining, frames left
            }
        }
    }
    if (!need_data) {
        // Every stream left is draining and has given all it had
        if (!dev_eod_) { b_->EndOfData(); dev_eod_ = true; }
        if (b_->Drained()) {
            CloseDevice(false);
            Guard g(*p_);
            // A write that came in meanwhile is played in a new session
            for (uint32_t i = 0; i < kSlots; ++i) {
                Stream& s = slots_[i];
                if (s.used && s.state == KOS_AUDIO_STATE_DRAINING && !AvailLocked(s)) {
                    s.state = KOS_AUDIO_STATE_STOPPED;
                    ClearQueue(s);
                }
            }
        }
        return kWaitStepMs;
    }
    // Drains heard to the end leave the mix while the others play on
    {
        Guard g(*p_);
        for (uint32_t i = 0; i < kSlots; ++i) {
            Stream& s = slots_[i];
            if (s.used && s.joined && s.state == KOS_AUDIO_STATE_DRAINING && !AvailLocked(s) && !UnplayedLocked(s)) {
                LeaveLocked(i);
                s.state = KOS_AUDIO_STATE_STOPPED;
            }
        }
    }
    return kWaitStepMs;
}

uint32_t Service::Pump() {
    if (!p_ || !b_) return 50;
    p_->LockHw();
    for (uint32_t i = 0; i < kSlots; ++i) {
        bool close;
        {
            Guard g(*p_);
            close = slots_[i].used && slots_[i].closing;
        }
        if (close) {
            void* block = StopSlot(i, true);
            if (block) p_->Free(block);
        }
    }
    const uint32_t sleep = Step();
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
        {
            Guard g(*p_);
            i = Lookup(mine[k], owner, true);
        }
        if (i < 0) { p_->UnlockHw(); continue; }
        void* block = StopSlot((uint32_t)i, true);
        p_->UnlockHw();
        if (block) p_->Free(block);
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
