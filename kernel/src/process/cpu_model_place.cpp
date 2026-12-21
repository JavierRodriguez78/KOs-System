// Where the adaptive service runs a model file (#278). kernel/docs/cpu_adaptive.md#gpu-or-cpu.
#include <process/cpu_model_place.hpp>

namespace kos { namespace process { namespace adaptive {

namespace {

PlaceWhy side_why(GpuSide s) {
    switch (s) {
        case GpuSide::NoDevice: return PlaceWhy::NoDevice;
        case GpuSide::Loading: return PlaceWhy::Loading;
        case GpuSide::Ready: return PlaceWhy::Free;
        case GpuSide::NoRoom: return PlaceWhy::NoRoom;
        case GpuSide::Wrong: return PlaceWhy::Wrong;
        case GpuSide::Failed: return PlaceWhy::Failed;
        case GpuSide::Lost: return PlaceWhy::Lost;
    }
    return PlaceWhy::NoDevice;
}

}  // namespace

void Placement::Move(Where w) {
    if (started_ && w != where_) {
        ++totals_.changes;
        if (w == Where::Gpu) ++totals_.to_gpu;
    }
    started_ = true;
    where_ = w;
}

void Placement::Wait() {
    retry_left_ = backoff_;
    backoff_ = backoff_ * 2 > kMaxRetryWindows ? kMaxRetryWindows : backoff_ * 2;
}

Where Placement::Choose(const PlaceInput& in, PlaceWhy& why, bool& retry) {
    retry = false;
    if (in.gpu == GpuSide::Failed && retry_left_ && --retry_left_ == 0) {
        retry = true;
        ++totals_.retries;
    }
    const bool usable = in.gpu == GpuSide::Ready;
    if (!usable) {
        free_ = busy_ = 0;
    } else if (in.busy) {
        ++busy_;
        free_ = 0;
        ++totals_.busy;
    } else {
        ++free_;
        busy_ = 0;
    }
    const Where cpu = in.cpu_ok ? Where::Cpu : Where::None;
    Where w;
    if (mode_ == RunMode::Cpu) {
        w = cpu;
        why = in.cpu_ok ? PlaceWhy::Forced : PlaceWhy::CpuTooSlow;
    } else if (mode_ == RunMode::Gpu) {
        w = usable ? Where::Gpu : Where::None;
        why = usable ? PlaceWhy::Forced : side_why(in.gpu);
    } else if (!usable) {
        w = cpu;
        why = side_why(in.gpu);
    } else if (!in.worth && in.cpu_ok) {
        w = Where::Cpu;
        why = PlaceWhy::Small;
    } else if (where_ == Where::Gpu) {
        // Stays until busy for long enough
        const bool leave = busy_ >= kToCpuWindows;
        w = leave ? cpu : Where::Gpu;
        why = leave ? PlaceWhy::Busy : PlaceWhy::Free;
    } else {
        const bool go = free_ >= kToGpuWindows;
        w = go ? Where::Gpu : cpu;
        why = go ? PlaceWhy::Free : in.busy ? PlaceWhy::Busy : PlaceWhy::Waiting;
    }
    Move(w);
    if (w == Where::Gpu) ++totals_.gpu; else if (w == Where::Cpu) ++totals_.cpu; else ++totals_.none;
    return w;
}

Where Placement::Fallback(GpuFail f, bool cpu_ok, PlaceWhy& why) {
    --totals_.gpu;
    free_ = 0;
    if (f == GpuFail::Busy) {
        ++busy_;
        ++totals_.busy;
        why = PlaceWhy::Busy;
    } else {
        busy_ = 0;
        ++totals_.failures;
        why = f == GpuFail::Lost ? PlaceWhy::Lost : PlaceWhy::Failed;
        if (f == GpuFail::Error) Wait();
    }
    const Where w = mode_ == RunMode::Auto && cpu_ok ? Where::Cpu : Where::None;
    Move(w);
    if (w == Where::Cpu) ++totals_.cpu; else ++totals_.none;
    return w;
}

const char* Name(RunMode v) {
    switch (v) {
        case RunMode::Auto: return "auto";
        case RunMode::Cpu: return "cpu";
        case RunMode::Gpu: return "gpu";
    }
    return "?";
}

const char* Name(Where v) {
    switch (v) {
        case Where::None: return "none";
        case Where::Cpu: return "cpu";
        case Where::Gpu: return "gpu";
    }
    return "?";
}

const char* Name(GpuSide v) {
    switch (v) {
        case GpuSide::NoDevice: return "no-device";
        case GpuSide::Loading: return "loading";
        case GpuSide::Ready: return "ready";
        case GpuSide::NoRoom: return "no-room";
        case GpuSide::Wrong: return "wrong";
        case GpuSide::Failed: return "failed";
        case GpuSide::Lost: return "lost";
    }
    return "?";
}

const char* Name(PlaceWhy v) {
    switch (v) {
        case PlaceWhy::NoModel: return "no-model";
        case PlaceWhy::Forced: return "forced";
        case PlaceWhy::NoDevice: return "gpu-no-device";
        case PlaceWhy::Loading: return "gpu-loading";
        case PlaceWhy::NoRoom: return "gpu-no-room";
        case PlaceWhy::Wrong: return "gpu-wrong";
        case PlaceWhy::Failed: return "gpu-failed";
        case PlaceWhy::Lost: return "gpu-lost";
        case PlaceWhy::Small: return "small";
        case PlaceWhy::Busy: return "gpu-busy";
        case PlaceWhy::Waiting: return "waiting";
        case PlaceWhy::Free: return "gpu-free";
        case PlaceWhy::CpuTooSlow: return "cpu-too-slow";
    }
    return "?";
}

}}}  // namespace kos::process::adaptive
