#pragma once

// The PCM service behind <kos/audio.h> (#34). No kernel dependencies: the
// kernel gives it a Platform (process id, clock, sleep, locks, memory) and a
// Backend (the hardware output stream); the host tests give it fakes.
//
// Programs' threads call the API functions: they validate, copy frames into
// the stream's queue (a ring of buffer_frames) and wait by sleeping. One
// service thread calls Pump() every few milliseconds: it moves queued frames
// into the hardware ring and runs the hardware stream's life (open, start,
// end of data, close). Stop and close silence the hardware in the caller's
// thread, so a stop is heard at once.
//
// For now there is one output device and one open stream on it at a time
// (mixing several is #35). Programs run in ring 0: the checks catch
// mistakes, they do not isolate programs.

#include <kos/audio.h>

namespace kos { namespace audio {

// The hardware output: interleaved S16LE stereo frames at the device rate.
// Called by the pump, and by Stop/Close, always holding the hardware lock.
class Backend {
public:
    struct Device {
        uint32_t rate;           // Hz
        uint32_t period_frames;  // the hardware takes frames in blocks of this size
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
    // Underrun gaps since Open
    virtual uint32_t Underruns() = 0;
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
    static constexpr uint32_t kMaxDeviceStreams = 1;     // open at a time on the device (until #35)
    static constexpr uint32_t kDefaultBufferFrames = 8192;
    static constexpr uint32_t kStageFrames = 1024;       // frames the pump moves per copy
    static constexpr uint32_t kDeviceId = 1;
    static constexpr uint32_t kWaitStepMs = 2;           // how often waiting calls look again

    constexpr Service() : p_(nullptr), b_(nullptr), slots_{}, gen_(0), stage_{} {}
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

    // The service thread: one step of moving frames to the hardware.
    // Returns the milliseconds to sleep before the next step.
    uint32_t Pump();
    // A process ended: close its streams. Returns how many there were.
    uint32_t ProcessExit(uint32_t owner);
    // Streams open (all processes)
    uint32_t OpenStreams();

private:
    struct Stream {
        bool used;
        uint32_t gen;               // in the handle: a reused slot refuses old handles
        uint32_t owner;
        uint32_t state;             // KOS_AUDIO_STATE_*
        uint32_t channels, frame_bytes, rate;
        uint32_t buffer_frames, start_frames;
        uint8_t* queue;             // ring of buffer_frames frames
        uint32_t head, count;       // oldest queued frame, frames queued
        uint32_t stop_seq;          // stop/close count: waiting calls notice it
        // Hardware session (the pump's; read by Status)
        bool hw_open, hw_started, hw_eod;
        uint64_t hw_handed;         // frames given to the hardware this session
        uint32_t hw_unplayed;       // last known, for Status
        uint32_t hw_underruns;      // last known, this session
        uint64_t played_base;       // frames played in sessions already closed
        uint32_t underruns_base;
    };

    Platform* p_;
    Backend* b_;
    Stream slots_[kSlots];
    uint32_t gen_;
    int16_t stage_[kStageFrames * 2];

    int32_t Lookup(kos_audio_stream_t h, uint32_t owner) const;   // slot or -1 (lock held)
    static kos_audio_stream_t Handle(uint32_t slot, uint32_t gen) { return (gen << 8) | (slot + 1); }
    bool Device(Backend::Device* d);
    // Close the hardware session of stream i (hardware lock held, state lock not)
    void EndSession(uint32_t i);
    int32_t StopLocked(kos_audio_stream_t h, bool close);
};

const char* StateName(uint32_t state);

}} // namespace
