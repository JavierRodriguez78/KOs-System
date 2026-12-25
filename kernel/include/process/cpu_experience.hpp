// The adaptive service's experiences on disk (#474, kernel/docs/cpu_experience.md).
//
// One record per step with a complete sample: the model's six inputs, unscaled,
// what the rule and the model proposed, who was in charge, and what happened
// over the kHorizon windows after the next one. They go to a ring of fixed-size segment
// files, so that the learning of #476 has the real use of KOs to learn from.
//
// Plain C++ with fixed buffers and no kernel calls: the host tests build it.
// The files go through the Files interface; the kernel's is in
// cpu_experience_service.cpp.
#ifndef KOS_PROCESS_CPU_EXPERIENCE_HPP
#define KOS_PROCESS_CPU_EXPERIENCE_HPP

#include <process/cpu_adaptive.hpp>

namespace kos { namespace process { namespace experience {

using kos::common::uint8_t;
using kos::common::int8_t;
using kos::common::uint16_t;
using kos::common::int16_t;
using kos::common::uint32_t;
using kos::common::int32_t;
using kos::common::uint64_t;

// Decided before measuring (#474): the outcome of a step is measured over the
// same windows the pilot averages to judge a change (kMeasureWindows, #83).
constexpr uint32_t kHorizon = 5;
// The window right after a step is left out, as the pilot does: a change made
// at the step ran for only part of it (skip_ in cpu_adaptive_pilot.cpp)
constexpr uint32_t kSkip = 1;
constexpr uint32_t kWait = kSkip + kHorizon;          // windows a step waits for
constexpr uint8_t kFormat = 1;
constexpr uint32_t kRecordBytes = 64;
constexpr uint32_t kSegments = 16;
constexpr uint32_t kSegmentRecords = 2048;            // 128 KiB a segment, 2 MiB in all
constexpr uint32_t kBatch = 32;                       // records per write
constexpr uint32_t kPending = 2 * kBatch;             // held in memory at most

constexpr int8_t kNoProposal = -128;
constexpr uint32_t kNone = 0xFFFFFFFFu;               // telemetry::kNone
constexpr uint16_t kNone16 = 0xFFFFu;
constexpr int16_t kNoQuota = -1;

// Who was in charge of the quota when the step was taken
enum class Charge : uint8_t { Nobody = 0, Rule = 1, Model = 2 };

enum Flags : uint8_t {
    kPartial = 1,        // fewer than kHorizon windows: a gap, an incomplete sample or a stop
    kExplored = 2,       // the quota changed at this step as a try of the pilot's own (#475)
    kKnownFlags = kPartial | kExplored,
};

// One step with a complete sample, and its outcome. Only counts and times,
// the same as the telemetry: never keys, mouse positions or text.
struct Entry {
    uint32_t number = 0;             // the store's, one more per record, across boots
    uint32_t boot = 0;               // the store's, one more each time it opens
    uint32_t seq = 0;                // the telemetry sample's (restarts at boot)
    uint8_t cpus = 0;
    Charge charge = Charge::Nobody;
    int8_t rule_pp = kNoProposal;    // -10, -5, 0, +5, +10, or kNoProposal
    int8_t model_pp = kNoProposal;
    // The model's inputs, in the sample's units (cpu_model.md)
    uint16_t cpu_permille = kNone16;
    uint16_t background_permille = kNone16;
    int16_t quota_permille = kNoQuota;
    uint16_t ready_tasks = 0;        // clamped to 65535
    uint32_t frame_us = kNone;
    uint32_t ram_free_kib = 0, ram_total_kib = 0;
    uint32_t background_units = 0;
    uint16_t frames = 0;             // clamped to 65535
    // The outcome over the next windows
    uint8_t windows = 0;             // complete windows found, at most kHorizon
    uint8_t frame_windows = 0;       // of them, with a frame time
    uint32_t mean_frame_us = kNone;
    uint32_t background_units_sum = 0;
    int16_t quota_end_permille = kNoQuota;
    uint8_t flags = 0;
};

// The record's bytes: little-endian, with a CRC-32 of the first 60 (docs)
void Encode(const Entry& e, uint8_t out[kRecordBytes]);
bool Decode(const uint8_t in[kRecordBytes], Entry& e);      // false: not a valid record

// The step of a record taken with a complete sample, or false
bool FromRecord(const adaptive::Record& r, Charge charge, Entry& e);

// Waits kWait windows after each step to fill in its outcome from the last
// kHorizon of them. A window that is not the next one, or not complete, ends
// the steps waiting as partial.
class Horizon {
public:
    // A record of the service; its finished entries go to out (up to kWait + 1)
    uint32_t Push(const adaptive::Record& r, Charge charge, Entry* out);
    uint32_t Flush(Entry* out);      // the steps waiting, as partial; at a stop
    void Clear() { n_ = 0; last_seq_ = 0; }
    uint32_t Waiting() const { return n_; }
private:
    uint32_t Close(uint32_t i, Entry* out, uint32_t k);
    Entry wait_[kWait];
    uint64_t frame_sum_[kWait] = {};
    uint8_t seen_[kWait] = {};       // windows seen, the skipped one included
    uint32_t n_ = 0;
    uint32_t last_seq_ = 0;
};

// The files: one directory with kSegments segments, exp00.bin ... exp15.bin
class Files {
public:
    virtual int32_t Size(const char* path) = 0;            // -1: missing
    virtual int32_t ReadAt(const char* path, uint32_t offset, uint8_t* buf, uint32_t len) = 0;
    virtual bool Write(const char* path, const uint8_t* data, uint32_t len, bool append) = 0;
    virtual bool MakeDir(const char* path) = 0;
    // For the learned weights (#477); the store does not need them
    virtual bool Remove(const char* path) { (void)path; return false; }
    virtual bool Rename(const char* from, const char* to) { (void)from; (void)to; return false; }   // fails if `to` exists
protected:
    ~Files() = default;
};

constexpr const char* kDir = "/var/lib/cpuadapt";
void SegmentPath(uint32_t index, char out[32]);           // /var/lib/cpuadapt/expNN.bin

enum class Status : uint8_t { Closed, Ok, NoDir, WriteFailed };
const char* Name(Status s);

class Store {
public:
    // Finds where the last boot stopped. A segment whose size is not a whole
    // number of records (a cut halfway through a write) is left: the next
    // record goes to the next segment.
    Status Open(Files& f);
    // Numbers the entries and writes them; false on a write error, with the
    // records not written left out (the caller counts them)
    bool Append(Files& f, Entry* e, uint32_t n);
    Status GetStatus() const { return status_; }
    uint32_t Boot() const { return boot_; }
    uint32_t NextNumber() const { return next_; }
    uint32_t Segment() const { return seg_; }
    uint32_t SegmentFill() const { return fill_; }
private:
    Status status_ = Status::Closed;
    uint32_t boot_ = 0, next_ = 1;
    uint32_t seg_ = 0, fill_ = 0;
    bool fresh_ = false;             // the segment is reused: replace, then append
};

}}}  // namespace kos::process::experience

#endif
