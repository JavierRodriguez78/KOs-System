// The adaptive service's experiences on disk (#474). kernel/docs/cpu_experience.md.
#include <process/cpu_experience.hpp>
#include <process/cpu_model_file.hpp>

namespace kos { namespace process { namespace experience {

namespace {

constexpr uint16_t kMagic = 0x584B;                 // "KX"
static_assert(kNone == telemetry::kNone, "the same \"no value\" as the telemetry");

void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint16_t clamp16(uint32_t v) { return v > 0xFFFEu ? 0xFFFEu : (uint16_t)v; }
uint16_t permille16(uint32_t v) { return v == kNone ? kNone16 : clamp16(v); }

int8_t pp(const adaptive::Proposal& p) { return p.proposed ? (int8_t)p.delta_pp : kNoProposal; }

bool valid_pp(int8_t v) { return v == kNoProposal || v == -10 || v == -5 || v == 0 || v == 5 || v == 10; }

}  // namespace

void Encode(const Entry& e, uint8_t out[kRecordBytes]) {
    for (uint32_t i = 0; i < kRecordBytes; ++i) out[i] = 0;
    put16(out + 0, kMagic);
    out[2] = kFormat;
    out[3] = (uint8_t)cpumodel::kFeatureVersion;
    put32(out + 4, e.number);
    put32(out + 8, e.boot);
    put32(out + 12, e.seq);
    out[16] = e.cpus;
    out[17] = (uint8_t)e.charge;
    out[18] = (uint8_t)e.rule_pp;
    out[19] = (uint8_t)e.model_pp;
    put16(out + 20, e.cpu_permille);
    put16(out + 22, e.background_permille);
    put16(out + 24, (uint16_t)e.quota_permille);
    put16(out + 26, e.ready_tasks);
    put32(out + 28, e.frame_us);
    put32(out + 32, e.ram_free_kib);
    put32(out + 36, e.ram_total_kib);
    put32(out + 40, e.background_units);
    put16(out + 44, e.frames);
    out[46] = e.windows;
    out[47] = e.frame_windows;
    put32(out + 48, e.mean_frame_us);
    put32(out + 52, e.background_units_sum);
    put16(out + 56, (uint16_t)e.quota_end_permille);
    out[58] = e.flags;
    // out[59] reserved, 0
    put32(out + 60, cpumodel::Crc32(0, out, 60));
}

bool Decode(const uint8_t in[kRecordBytes], Entry& e) {
    if (get16(in) != kMagic || in[2] != kFormat || in[59] != 0) return false;
    if (get32(in + 60) != cpumodel::Crc32(0, in, 60)) return false;
    if (in[3] != cpumodel::kFeatureVersion) return false;
    Entry d;
    d.number = get32(in + 4);
    d.boot = get32(in + 8);
    d.seq = get32(in + 12);
    d.cpus = in[16];
    if (in[17] > (uint8_t)Charge::Model) return false;
    d.charge = (Charge)in[17];
    d.rule_pp = (int8_t)in[18];
    d.model_pp = (int8_t)in[19];
    if (!valid_pp(d.rule_pp) || !valid_pp(d.model_pp)) return false;
    d.cpu_permille = get16(in + 20);
    d.background_permille = get16(in + 22);
    d.quota_permille = (int16_t)get16(in + 24);
    d.ready_tasks = get16(in + 26);
    d.frame_us = get32(in + 28);
    d.ram_free_kib = get32(in + 32);
    d.ram_total_kib = get32(in + 36);
    d.background_units = get32(in + 40);
    d.frames = get16(in + 44);
    d.windows = in[46];
    d.frame_windows = in[47];
    d.mean_frame_us = get32(in + 48);
    d.background_units_sum = get32(in + 52);
    d.quota_end_permille = (int16_t)get16(in + 56);
    d.flags = in[58];
    if (d.number == 0 || d.windows > kHorizon || d.frame_windows > d.windows || (d.flags & ~kKnownFlags)) return false;
    e = d;
    return true;
}

bool FromRecord(const adaptive::Record& r, Charge charge, Entry& e) {
    if (r.input != adaptive::Input::Ok || !r.seq) return false;
    Entry d;
    d.seq = r.seq;
    d.cpus = r.cpus;
    d.charge = charge;
    d.rule_pp = pp(r.rule);
    d.model_pp = pp(r.model);
    d.cpu_permille = permille16(r.cpu_permille);
    d.background_permille = permille16(r.background_permille);
    d.quota_permille = r.quota_permille < 0 ? kNoQuota : (int16_t)clamp16((uint32_t)r.quota_permille);
    d.ready_tasks = clamp16(r.ready_tasks);
    d.frame_us = r.frame_us;
    d.ram_free_kib = r.ram_free_kib;
    d.ram_total_kib = r.ram_total_kib;
    d.background_units = r.background_units;
    d.frames = clamp16(r.frames);
    if (r.explored) d.flags |= kExplored;
    e = d;
    return true;
}

uint32_t Horizon::Close(uint32_t i, Entry* out, uint32_t k) {
    Entry& e = wait_[i];
    if (e.frame_windows) e.mean_frame_us = (uint32_t)(frame_sum_[i] / e.frame_windows);
    if (e.windows < kHorizon) e.flags |= kPartial;
    out[k] = e;
    for (uint32_t j = i + 1; j < n_; ++j) {
        wait_[j - 1] = wait_[j]; frame_sum_[j - 1] = frame_sum_[j]; seen_[j - 1] = seen_[j];
    }
    --n_;
    return k + 1;
}

uint32_t Horizon::Push(const adaptive::Record& r, Charge charge, Entry* out) {
    uint32_t k = 0;
    Entry step;
    const bool complete = FromRecord(r, charge, step);
    // The steps waiting see this window only if it is the next one and complete
    const bool next = complete && last_seq_ && r.seq == last_seq_ + 1;
    for (uint32_t i = 0; i < n_;) {
        Entry& e = wait_[i];
        if (!next) { k = Close(i, out, k); continue; }
        if (++seen_[i] > kSkip) {
            ++e.windows;
            if (r.frame_us != telemetry::kNone) { frame_sum_[i] += r.frame_us; ++e.frame_windows; }
            e.background_units_sum += r.background_units;
            e.quota_end_permille = step.quota_permille;
        }
        if (seen_[i] >= kWait) { k = Close(i, out, k); continue; }
        ++i;
    }
    if (r.seq) last_seq_ = complete ? r.seq : 0;
    if (complete && n_ < kWait) {
        wait_[n_] = step;
        frame_sum_[n_] = 0;
        seen_[n_] = 0;
        ++n_;
    }
    return k;
}

uint32_t Horizon::Flush(Entry* out) {
    uint32_t k = 0;
    while (n_) k = Close(0, out, k);
    last_seq_ = 0;
    return k;
}

void SegmentPath(uint32_t index, char out[32]) {
    const char* dir = kDir;
    uint32_t o = 0;
    for (; dir[o]; ++o) out[o] = dir[o];
    const char* name = "/exp";
    for (uint32_t i = 0; name[i]; ++i) out[o++] = name[i];
    out[o++] = (char)('0' + (index / 10) % 10);
    out[o++] = (char)('0' + index % 10);
    const char* ext = ".bin";
    for (uint32_t i = 0; ext[i]; ++i) out[o++] = ext[i];
    out[o] = 0;
}

const char* Name(Status s) {
    switch (s) {
        case Status::Closed: return "closed";
        case Status::Ok: return "ok";
        case Status::NoDir: return "no-dir";
        case Status::WriteFailed: return "write-failed";
    }
    return "?";
}

Status Store::Open(Files& f) {
    status_ = Status::Closed;
    if (!f.MakeDir("/var") || !f.MakeDir("/var/lib") || !f.MakeDir(kDir)) return status_ = Status::NoDir;
    uint32_t best_number = 0, best_seg = 0, best_fill = 0, max_boot = 0;
    bool best_whole = true;
    for (uint32_t s = 0; s < kSegments; ++s) {
        char path[32];
        SegmentPath(s, path);
        const int32_t size = f.Size(path);
        if (size <= 0) continue;
        const uint32_t records = (uint32_t)size / kRecordBytes;
        // The newest valid record of the segment, from its end
        for (uint32_t back = 0; back < records && back < 4; ++back) {
            uint8_t buf[kRecordBytes];
            Entry e;
            if (f.ReadAt(path, (records - 1 - back) * kRecordBytes, buf, kRecordBytes) != (int32_t)kRecordBytes) break;
            if (!Decode(buf, e)) continue;
            if (e.boot > max_boot) max_boot = e.boot;
            if (e.number > best_number) {
                best_number = e.number;
                best_seg = s;
                best_fill = records;
                best_whole = (uint32_t)size % kRecordBytes == 0;
            }
            break;
        }
    }
    boot_ = max_boot + 1;
    next_ = best_number + 1;
    if (!best_number) { seg_ = 0; fill_ = 0; fresh_ = true; }
    else if (!best_whole || best_fill >= kSegmentRecords) { seg_ = (best_seg + 1) % kSegments; fill_ = 0; fresh_ = true; }
    else { seg_ = best_seg; fill_ = best_fill; fresh_ = false; }
    return status_ = Status::Ok;
}

bool Store::Append(Files& f, Entry* e, uint32_t n) {
    if (status_ == Status::Closed || status_ == Status::NoDir) return false;
    uint8_t buf[kBatch * kRecordBytes];
    while (n) {
        if (fill_ >= kSegmentRecords) { seg_ = (seg_ + 1) % kSegments; fill_ = 0; fresh_ = true; }
        uint32_t chunk = kSegmentRecords - fill_;
        if (chunk > n) chunk = n;
        if (chunk > kBatch) chunk = kBatch;
        for (uint32_t i = 0; i < chunk; ++i) {
            e[i].number = next_ + i;
            e[i].boot = boot_;
            Encode(e[i], buf + i * kRecordBytes);
        }
        char path[32];
        SegmentPath(seg_, path);
        // A reused segment starts again: its old records are the oldest ones
        if (!f.Write(path, buf, chunk * kRecordBytes, !fresh_)) { status_ = Status::WriteFailed; return false; }
        fresh_ = false;
        status_ = Status::Ok;
        next_ += chunk;
        fill_ += chunk;
        e += chunk;
        n -= chunk;
    }
    return true;
}

}}}  // namespace kos::process::experience
