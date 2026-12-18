#pragma once

// The PCM service behind <kos/audio.h> (#34, mixing #35). No kernel
// dependencies: the kernel gives it a Platform (process id, clock, sleep,
// locks, memory) and a Backend (the hardware output stream); the host tests
// give it fakes.
//
// Programs' threads call the API functions: they validate, copy frames into
// the stream's queue (a ring of buffer_frames) and wait by sleeping. One
// service thread calls Pump() every few milliseconds: it mixes the queues of
// every playing stream into the one hardware stream and runs its life (open,
// start, end of data, close). Stop, close and volume changes act in the
// caller's thread, so they are heard at once: the mix the hardware has not
// fetched yet is taken back (Backend::Rewind) and mixed again.
//
// Programs run in ring 0: the checks catch mistakes, they do not isolate
// programs. See kernel/docs/audio_api.md, "Implementation".

#include <kos/audio.h>

namespace kos { namespace audio {

// The hardware output: interleaved S16LE stereo frames at the device rate.
// Called by the pump, and by Stop/Close, always holding the hardware lock.
class Backend {
public:
    struct Device {
        uint32_t rate;           // Hz
        uint32_t period_frames;  // the hardware takes frames in blocks of this size
        uint32_t ring_frames;    // frames written ahead of what is heard, at most
        const char* name;
    };
    // False when there is no output device
    virtual bool Describe(Device* out) = 0;
    // Take the output and open its stream, muted and not running
    virtual bool Open() = 0;
    // Frames Write would take now
    virtual uint32_t Free() = 0;
    virtual uint32_t Write(const int16_t* stereo, uint32_t frames) = 0;
    // Run the DMA and unmute
    virtual bool Start() = 0;
    // No more data for now: running out is not an underrun (a Write resumes)
    virtual void EndOfData() = 0;
    // After EndOfData, everything written has been played
    virtual bool Drained() = 0;
    // Written frames not played yet (underrun silence excluded)
    virtual uint32_t Unplayed() = 0;
    // Take back up to max_frames of the newest written frames that are not on
    // their way yet, keeping keep_frames of margin; the next Write replaces
    // them. Returns the frames taken back.
    virtual uint32_t Rewind(uint32_t keep_frames, uint32_t max_frames) = 0;
    // The device failed (the stream cannot go on)
    virtual bool Failed() = 0;
    // Mute, stop the DMA, free the stream and give the output back
    virtual void Close() = 0;
protected:
    ~Backend() {}
};

class Platform {
public:
    // The calling process (its address space): owner of the streams it opens
    virtual uint32_t Owner() = 0;
    virtual uint32_t NowMs() = 0;
    // Sleep the calling thread (API calls that wait)
    virtual void Sleep(uint32_t ms) = 0;
    // Short critical sections on the streams' state; never held while waiting
    virtual uint32_t Lock() = 0;
    virtual void Unlock(uint32_t token) = 0;
    // The hardware lock: held by the pump for one step and by Stop/Close
    // while they silence the hardware. May sleep to acquire.
    virtual void LockHw() = 0;
    virtual void UnlockHw() = 0;
    virtual void* Alloc(uint32_t bytes) = 0;
    virtual void Free(void* p) = 0;
    virtual void Log(const char* line) = 0;
protected:
    ~Platform() {}
};

class Service {
public:
    static constexpr uint32_t kSlots = 8;               // streams the service holds
    static constexpr uint32_t kMaxDeviceStreams = 8;     // open at a time on the device (all processes)
    static constexpr uint32_t kDefaultBufferFrames = 8192;
    static constexpr uint32_t kStageFrames = 1024;       // frames the mixer renders per block
    static constexpr uint32_t kDefaultRingFrames = 8192; // when the backend does not say
    static constexpr uint32_t kRuns = 8;                 // runs of a stream not played yet
    static constexpr uint32_t kDeviceId = 1;
    static constexpr uint32_t kWaitStepMs = 2;           // how often waiting calls look again

    constexpr Service() : p_(nullptr), b_(nullptr), slots_{}, gen_(0), dev_open_(false), dev_started_(false),
        dev_eod_(false), mix_pos_(0), play_pos_(0), period_(0), ring_(0), master_volume_(KOS_AUDIO_VOLUME_UNITY),
        master_muted_(false), clipped_(0), stage_{}, acc_{} {}
    void Init(Platform& platform, Backend& backend) { p_ = &platform; b_ = &backend; }

    // <kos/audio.h>, for the calling process
    int32_t DeviceCount();
    int32_t DeviceInfo(uint32_t index, kos_audio_device_info_t* out);
    int32_t Open(const kos_audio_stream_desc_t* desc, kos_audio_stream_t* out);
    int32_t StreamInfo(kos_audio_stream_t s, kos_audio_stream_info_t* out);
    int32_t Write(kos_audio_stream_t s, const void* data, uint32_t frames, uint32_t timeout_ms);
    int32_t Status(kos_audio_stream_t s, kos_audio_status_t* out);
    int32_t Wait(kos_audio_stream_t s, uint32_t min_free, uint32_t timeout_ms);
    int32_t Drain(kos_audio_stream_t s, uint32_t timeout_ms);
    int32_t Stop(kos_audio_stream_t s);
    int32_t Close(kos_audio_stream_t s);
    // Invalidate immediately; audiod (or the process reaper) does the hardware work.
    int32_t CloseDeferred(kos_audio_stream_t s);
    int32_t SetVolume(kos_audio_stream_t s, uint32_t volume, uint32_t muted);
    int32_t GetVolume(kos_audio_stream_t s, uint32_t* volume, uint32_t* muted);
    int32_t SetMasterVolume(uint32_t device, uint32_t volume, uint32_t muted);
    int32_t GetMasterVolume(uint32_t device, uint32_t* volume, uint32_t* muted);

    // The service thread: one step of mixing into the hardware.
    // Returns the milliseconds to sleep before the next step.
    uint32_t Pump();
    // A process ended: close its streams. Returns how many there were.
    uint32_t ProcessExit(uint32_t owner);
    // Streams open (all processes)
    uint32_t OpenStreams();
    // Samples the mix clipped to the 16-bit range (saturation), since boot
    uint32_t Clipped() const { return clipped_; }

private:
    // Frames of one stream at device positions [start, end)
    struct Run { uint64_t start, end; };
    struct Stream {
        bool used;
        bool closing;
        uint32_t gen;               // in the handle: a reused slot refuses old handles
        uint32_t owner;
        uint32_t state;             // KOS_AUDIO_STATE_*
        uint32_t channels, frame_bytes, rate;
        uint32_t buffer_frames, start_frames;
        uint8_t* queue;             // ring of buffer_frames frames (one block with hist)
        uint32_t head, count;       // oldest queued frame, frames queued
        uint32_t stop_seq;          // stop/close count: waiting calls notice it
        uint32_t volume;            // 0..KOS_AUDIO_VOLUME_UNITY
        bool muted;
        // Rate conversion (#36), when rate != the device's: linear
        // interpolation with an exact rational phase. The output frame sits
        // at x0 + rs_phase / rs_out of the way to the next queued frame.
        bool rs;                    // converts
        uint32_t rs_in, rs_out;     // stream rate, device rate
        bool rs_have;               // rs_x0 holds the current frame
        int16_t rs_x0[2];
        uint32_t rs_phase;          // 0..rs_out-1
        uint32_t rs_skip;           // frames already passed, not queued yet (rs_in > rs_out)
        // In the mix. Changed under both locks; Status reads them under the state lock.
        bool joined;                // its frames go into the device session
        bool starving;              // ran dry while playing: counted once until data comes
        int16_t* hist;              // its stereo frames by device position (p % hist_frames), to mix again
        uint32_t hist_frames;
        Run runs[kRuns];            // where its frames are, oldest first
        uint32_t nruns;
        uint64_t handed;            // device frames it gave the mix since it joined
        uint64_t in_taken;          // its own frames those came from
        uint64_t played_base;       // its own frames played before that
        uint64_t played_shown;      // the most Status reported: converting, the
                                    // estimate may wobble a frame; it never goes back
        uint32_t underruns;
    };

    Platform* p_;
    Backend* b_;
    Stream slots_[kSlots];
    uint32_t gen_;
    // The device session: the pump's, and Stop/Close/volume's, under the
    // hardware lock. Positions count data frames handed to the hardware.
    bool dev_open_, dev_started_, dev_eod_;
    uint64_t mix_pos_;          // handed so far
    uint64_t play_pos_;         // of those, played (as of the last pump step)
    uint32_t period_, ring_;    // of the device, as of the session's open
    uint32_t master_volume_;
    bool master_muted_;
    uint32_t clipped_;
    int16_t stage_[kStageFrames * 2];
    int32_t acc_[kStageFrames * 2];

    int32_t Lookup(kos_audio_stream_t h, uint32_t owner, bool include_closing = false) const;   // slot or -1 (lock held)
    static kos_audio_stream_t Handle(uint32_t slot, uint32_t gen) { return (gen << 8) | (slot + 1); }
    bool Device(Backend::Device* d);
    int32_t StopLocked(kos_audio_stream_t h, bool close);
    // Stop slot i, and free it if `close` (hardware lock held). Returns the
    // memory to free once the hardware lock is released.
    void* StopSlot(uint32_t i, bool close);

    // Mixing; all with the hardware lock held
    uint32_t Step();
    bool OpenDevice();
    void CloseDevice(bool error);           // every stream leaves the mix
    void LeaveLocked(uint32_t i);           // stream i leaves; its handed frames count as played
    void JoinLocked(uint32_t i);
    // Take back the mix not fetched yet (at most max_drop frames) and mix it
    // again: `exclude` (or -1) drops out of it, streams in join_mask add
    // their queued frames to it. Returns the frames taken back.
    uint32_t Remix(int32_t exclude, uint32_t join_mask, uint32_t max_drop);
    // Make up to n device frames of stream i from its queue (converting the
    // rate if needed) into its history at device positions at..; returns
    // how many (state lock held)
    uint32_t TakeLocked(uint32_t i, uint64_t at, uint32_t n);
    // Device frames stream s can give now (state lock held)
    uint32_t AvailLocked(const Stream& s) const;
    // Device frames as the stream's own frames (rounded up)
    static uint64_t ToStream(const Stream& s, uint64_t device_frames);
    static void ClearQueue(Stream& s);       // empty it, and the converter's state
    void PopFrame(Stream& s, int16_t out[2]);
    void PeekFrame(const Stream& s, int16_t out[2]) const;
    // Forget stream i's frames from device position `at` on (state lock held)
    void TruncateLocked(uint32_t i, uint64_t at);
    // Mix device positions [from, from + n) into stage_ (n <= kStageFrames)
    void Render(uint64_t from, uint32_t n);
    uint32_t UnplayedLocked(const Stream& s) const;
    // Its sound ends before the mix position (it joined with too little
    // queued): it must join again from there, not take frames at mix_pos_
    bool Behind(const Stream& s) const;
};

const char* StateName(uint32_t state);

}} // namespace
